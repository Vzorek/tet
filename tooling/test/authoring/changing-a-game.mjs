// A game changed while it runs on simulated devices: a rule, a field, a class's name, a class taken away, a value of the setup, a screen.
// After each the author builds and runs, and sees what is left of the game that ran, of its setup, its links and its devices
// (docs/app.md#build-and-run). Then a setup changed in Prepare beside setup.ts (docs/app.md#setups-changed-in-prepare), which real
// devices get; no board is there, so Prepare shows them without one.
import assert from "node:assert/strict";
import { readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { journey, until } from "./journey.mjs";
import { app, command, run, typeFile } from "./app.mjs";
import { files, game as rules, setup } from "./harvest.mjs";

await journey("changing-a-game", "Changing a game mid-work", async (j) => {
  let before, source = rules, scenario = files["scenario.json"], organizer = setup;
  const page = await j.page(), at = app(page), game = at.game;
  const replaced = (text, ...changes) => changes.reduce((now, [from, to]) => { assert.ok(now.includes(from), `"${from}" is there to change`); return now.replaceAll(from, to); }, text);
  const open = async (name) => {
    await at.mode("Editor");
    await page.getByRole("treeitem", { name, exact: true }).click();
    await page.locator("#file-name", { hasText: name }).waitFor();
  };
  const edit = async (name, text) => { await open(name); await typeFile(page, j, name, text); };
  const errors = async () => (await page.locator("#build-problems button", { hasText: "ERROR" }).allInnerTexts()).map((one) => one.replace(/\s*\n\s*/g, " "));
  const building = () => page.locator("#build-state", { hasText: "Building" }).waitFor();
  const pressBuild = () => Promise.all([building(), page.getByRole("button", { name: "Build", exact: true }).click()]);
  const pressRun = () => page.getByRole("button", { name: "Build and run", exact: true }).first().click();
  const built = () => page.locator("#build-state", { hasText: "Built" }).waitFor({ timeout: 120_000 });
  const failed = () => page.locator("#build-state", { hasText: "Build failed" }).waitFor({ timeout: 120_000 });

  const list = game.locator("#live-devices"), notice = game.locator("#notice"), rows = game.locator("#setup-list .row");
  const flour = async () => Number(/flour=(\d+)/.exec(await list.innerText())?.[1] ?? -1);
  const clock = async () => { const [m, s] = (await game.locator("#simulated-time").innerText()).split(":"); return m * 60 + Number(s); };
  /** Lets the game go on, faster, until there is something to lose. */
  const played = async (done = async () => await flour() >= 4) => { await at.speed("10×"); await until(done, "a game under way"); await at.speed("1×"); };
  /** The game just started again: nothing of the one before is in it, and nothing was asked or said about that. */
  const anew = async () => {
    assert.ok(await clock() < 15, "the game starts over");
    assert.equal(await at.asking.count(), 0, "without a question");
    assert.equal(await notice.innerText(), "", "and without a word");
  };
  /** What Prepare's form has for the setup: its values and the devices they are for. */
  const form = async () => {
    await at.mode("Prepare");
    await rows.first().getByRole("button", { name: /^More/ }).click();
    await game.getByRole("button", { name: "Edit setup", exact: true }).click();
    await game.getByLabel("Game values").waitFor();
    return { values: await game.getByLabel("Game values").inputValue(), devices: await game.locator("[name=assignments]").inputValue() };
  };
  const closeForm = () => game.locator("#setup-form").getByRole("button", { name: "Close" }).click();
  const lose = async (worth) => {
    await game.getByLabel("Game values").fill(`stormLoss=${worth}`);
    await game.getByRole("button", { name: "Save setup" }).click();
    await notice.filter({ hasText: "Saved." }).waitFor();
  };
  /** Who has a map icon in the list. */
  const flags = async () => (await list.locator("li", { has: page.locator(".pick svg") }).allInnerTexts()).map((one) => one.split("\n").slice(0, 2).join(" ").trim());
  /** Waits for a problem in `name`. */
  const problem = (name) => page.locator("#build-problems button", { hasText: `ERROR · ${name}` }).first().waitFor({ timeout: 120_000 });
  const real = page.frameLocator("#real-devices"), realRows = real.locator("#setup-list .row");
  /** The value of the first setup for real devices in Prepare's form, set to `worth` if it is given. */
  const realForm = async (worth) => {
    await realRows.first().getByRole("button", { name: /^More/ }).click();
    await real.getByRole("button", { name: "Edit setup", exact: true }).click();
    if (worth) {
      await real.getByLabel("Game values").fill(`stormLoss=${worth}`);
      await real.getByRole("button", { name: "Save setup" }).click();
      await real.locator("#notice", { hasText: "Saved." }).waitFor();
    }
    const value = await real.getByLabel("Game values").inputValue();
    await real.locator("#setup-form").getByRole("button", { name: "Close" }).click();
    return value;
  };
  const devices = (text) => text.split("\n").length;

  await j.step("The game runs, and is prepared", {
    goal: "My game plays. In Prepare I make the storm worse, mark Ann with a flag, and want Eva to be a second mill.",
    expect: "Each is done or refused in words I understand.",
  }, async ({ shot, text }) => {
    assert.equal(j.tet("init", j.folder).status, 0);
    for (const [name, text] of Object.entries({ ...files, "setup.ts": setup })) await writeFile(join(j.folder, name), text);
    await rm(join(j.folder, "player-generic.ts"));
    const studio = await j.serve("studio", j.folder);
    await page.goto(studio.url);
    await page.getByText("No simulated devices yet").waitFor();
    await run(page);
    await at.mode("Prepare");
    for (const name of ["Eva", "Cid", "Dan"]) await at.joined(name);
    const before = await form();
    assert.equal(before.values, "stormLoss=3"); assert.equal(devices(before.devices), 6);
    await lose(7);
    await shot(page, "The setup, changed in Prepare");
    await closeForm();

    await at.link("Eva", "mill");
    await at.agree("Change");
    // The setup made from the scenario says no power for another mill, and Prepare has no field to give one.
    await notice.filter({ hasText: "Not given to Eva." }).waitFor();
    await shot(page, "Eva cannot be a mill");
    await game.locator("#notice-details summary").click();
    await shot(page, "Why not");
    const why = await game.locator("#toast").innerText();
    assert.match(why, /class mill requires setup key power/);
    text("Why not", why);
    await game.locator("#notice-close").click();
    await game.getByRole("checkbox", { name: "Choose Eva", exact: true }).uncheck();
    await game.getByRole("checkbox", { name: /^Choose (A )?Ann$/ }).check();
    await game.locator("#give").getByRole("button", { name: /^Map icon/ }).click();
    await game.getByRole("button", { name: "Give them this icon" }).click();
    await notice.filter({ hasText: "icon" }).waitFor();
    await shot(page, "Ann has a flag");
    await at.mode("Play");
    await played();
    await shot(page, "The game under way");
  });

  await j.step("Change a rule", {
    goal: "The harvest goes on in a storm. I build only, to see whether the rule is right, and then run it.",
    expect: "The hammer leaves the running game alone; ▶ starts the new one from its start, with my setup as I prepared it.",
  }, async ({ shot }) => {
    source = replaced(source, ["grain.add(game.params.crop)).precondition(storm.inactive())", "grain.add(game.params.crop))"]);
    await edit("game.ts", source);
    await pressBuild(); await built();
    await at.mode("Play");
    assert.ok(await flour() >= 4, "the old game goes on");
    // Nothing says that what plays is the game before the change.
    await shot(page, "Built only: the game before the change still plays");
    await run(page);
    await anew();
    await shot(page, "Run: the game starts over");
    assert.equal((await form()).values, "stormLoss=7", "what Prepare changed stays");
    // Real devices say "changed here" at such a setup; simulated ones do not.
    assert.doesNotMatch(await rows.first().innerText(), /changed here/i);
    await shot(page, "The setup in Prepare is as it was left");
    await closeForm();
  });

  await j.step("Add a field", {
    goal: "Farmers count their loads. I add the field and press F5.",
    expect: "The new game shows the field, from zero.",
  }, async ({ shot }) => {
    await at.mode("Play");
    await played();
    source = replaced(source, ["storms: number({ min: 0, max: 100 }, 0) }", "storms: number({ min: 0, max: 100 }, 0), loads: number({ min: 0, max: 1000 }, 0) }"],
      ["const { grain, storms }", "const { grain, loads, storms }"], ["grain.subtract(5))\n", "[grain.subtract(5), loads.add(1)])\n"]);
    await edit("game.ts", source);
    await run(page, true);
    await anew();
    await played(async () => /loads=1/.test(await list.innerText()));
    await shot(page, "Loads are counted");
    assert.equal((await form()).values, "stormLoss=7");
    await closeForm();
  });

  await j.step("Rename a class, and find what used its name", {
    goal: "Farmers become growers. The build should lead me to everything that still says farmer.",
    expect: "All the places at once; the old game plays on until the new one is right.",
  }, async ({ shot, text }) => {
    source = replaced(source, ["farmer", "grower"], ["grower-generic", "farmer-generic"]);
    await edit("game.ts", source);
    await pressRun(); await failed();
    text("The first problems", (await errors()).join("\n"));
    // The screen of the class, farmer-generic.ts, is wrong too, and is not in the list yet.
    await shot(page, "Build failed");
    await at.mode("Play");
    assert.ok(await clock() > 0);
    await shot(page, "The old game plays on");
    organizer = replaced(organizer, ["rules.farmer", "rules.grower"]);
    await edit("setup.ts", organizer);
    await pressBuild();
    await until(async () => await page.locator("#build-state", { hasText: /^(Built|Build failed)/ }).count(), "the build is over");
    text("The next problems", (await errors()).join("\n"));
    await shot(page, "The setup is mended");
    await edit("farmer-generic.ts", replaced(files["farmer-generic.ts"], ["farmer", "grower"]));
    await pressBuild(); await built();
    // The build says it can be simulated, and the next step shows that it cannot: only running looks at the scenario.
    await page.locator("#diagnostics", { hasText: "Ready to simulate or export." }).waitFor();
    await shot(page, "Built: ready to simulate, it says");
    await pressRun(); await failed();
    assert.equal((await errors()).length, 5);
    text("And then the scenario's", (await errors()).join("\n"));
    await shot(page, "It is not: the scenario says farmer");
  });

  await j.step("Run it under its new name", {
    goal: "I mend the scenario and run.",
    expect: "Growers play; I am told if anything I prepared was lost.",
  }, async ({ shot }) => {
    scenario = replaced(scenario, ['"className": "farmer"', '"className": "grower"']);
    await edit("scenario.json", scenario);
    await run(page);
    await anew();
    // The red "Build failed" of the run before stays over the game that now plays, as the sources were built already.
    assert.match(await page.locator("#build-state").innerText(), /^Build failed/);
    await shot(page, "Growers play");
    // The change of class changed the scenario's setup, so what Prepare had made of it is gone; only looking there shows it.
    const now = await form();
    assert.equal(now.values, "stormLoss=3"); assert.match(now.devices, /grower/);
    await shot(page, "The storm is 3 again");
    await lose(7);
    await closeForm();
  });

  await j.step("Take away a class that a device plays", {
    goal: "No mill any more. Mill, the box, still has that class.",
    expect: "I am told which device cannot play, and what to do.",
  }, async ({ shot, text }) => {
    await at.mode("Play");
    await played();
    before = source;
    source = replaced(source, [/export const mill = [\s\S]*?\n\}\);\n\n/.exec(source)[0], ""], [/grower\.onEnter[\s\S]*?;\n\n/.exec(source)[0], ""],
      ["classes: [mill, grower]", "classes: [grower]"], ['    mill: { generic: "./mill-generic.ts" },\n', ""], [", transaction }", " }"]);
    await edit("game.ts", source);
    await pressRun(); await failed();
    text("What still says mill", (await errors()).join("\n"));
    await shot(page, "The setup still has a mill");
    organizer = replaced(organizer, [/\n\/\/ The painted[\s\S]*?power: 2 \}\);\n/.exec(organizer)[0], ""]);
    await edit("setup.ts", organizer);
    await pressRun();
    await problem("scenario.json");
    assert.deepEqual(await errors(), ['ERROR · scenario.json:18:20 The game has no class "mill"; it has grower, game.']);
    await shot(page, "So has a device of the scenario");
    const without = JSON.parse(scenario);
    without.devices.splice(1, 1);
    for (const action of without.actions) if (action.device) --action.device;
    await edit("scenario.json", JSON.stringify(without, null, 2));
    // The player still walks to Mill. Only a line at the right says so, without the file it is in; the list of problems is empty.
    j.allowed.push(/^scenario\.json has no device called "Mill"$/);
    await pressRun();
    await page.locator("#status", { hasText: 'scenario.json has no device called "Mill"' }).waitFor();
    assert.deepEqual(await errors(), []);
    await shot(page, "A player walks to the mill that is gone");
    await edit("players.ts", replaced(files["players.ts"], ['"Mill"', "{ x: 40, y: 30 }"]));
    await run(page);
    await anew();
    assert.equal((await form()).values, "stormLoss=3");
    await closeForm();
    await at.mode("Play");
    await at.joined("Ben");
    // The devices are numbered as the scenario lists them, and a map icon is a number's: without Mill, Ann's flag is Ben's.
    assert.deepEqual(await flags(), ["B Ben"]);
    await shot(page, "Growers alone, and the flag is Ben's");
  });

  await j.step("Go back", {
    goal: "It was better with a mill. I undo it file by file and run.",
    expect: "The game, its devices and Ann's flag are as before.",
  }, async ({ shot }) => {
    for (const [name, text] of [["game.ts", source = before], ["setup.ts", organizer = replaced(setup, ["rules.farmer", "rules.grower"])], ["scenario.json", scenario], ["players.ts", files["players.ts"]]]) {
      await open(name);
      await page.locator("#editor .view-lines").first().click();
      await page.keyboard.press("ControlOrMeta+Z");
      await until(async () => (await readFile(join(j.folder, name), "utf8")) === text, `${name} as before`);
    }
    await shot(page, "Undone in each file");
    await run(page);
    await anew();
    await at.joined("Mill"); await at.joined("Ann");
    assert.deepEqual(await flags(), ["A Ann"]);
    await shot(page, "The mill is back");
    // What was changed in Prepare does not come back with the files.
    assert.equal((await form()).values, "stormLoss=3");
    await closeForm();
  });

  await j.step("Change a value of the setup", {
    goal: "The storm takes 7 by what I set in Prepare. Now I write 4 into the files.",
    expect: "4 counts from now on, and I am told that my 7 is gone.",
  }, async ({ shot }) => {
    await form();
    await lose(7);
    await closeForm();
    organizer = replaced(organizer, ["stormLoss: 3", "stormLoss: 4"]);
    await edit("setup.ts", organizer);
    await run(page);
    // setup.ts is for real devices; the simulated ones have the scenario's values, and nothing says so.
    assert.equal((await form()).values, "stormLoss=7");
    await shot(page, "4 in setup.ts changes nothing here");
    await closeForm();
    scenario = replaced(scenario, ['"stormLoss": 3', '"stormLoss": 4']);
    await edit("scenario.json", scenario);
    await run(page);
    await anew();
    assert.equal((await form()).values, "stormLoss=4");
    await shot(page, "4 in scenario.json does, and 7 is gone without a word");
    await closeForm();
  });

  await j.step("Change only a screen", {
    goal: "The growers' screen should say Sack for Grain. Nothing of the rules changes.",
    expect: "I see the new screen soon, and would like the game to go on from where it was.",
  }, async ({ shot }) => {
    await at.mode("Play");
    await played();
    await at.row("A").click();
    await game.locator(".box.pinned summary", { hasText: "Details" }).click();
    // What a device has on its screen is nowhere in Play, so the change of one cannot be seen there.
    assert.doesNotMatch(await game.locator("body").innerText(), /Grain: \d/);
    await shot(page, "Ann before");
    await edit("farmer-generic.ts", replaced(files["farmer-generic.ts"], ["farmer", "grower"], ["Grain: ", "Sack: "]));
    await run(page);
    await anew();
    await at.joined("Ann");
    await at.row("A").click();
    await game.locator(".box.pinned summary", { hasText: "Details" }).click();
    assert.doesNotMatch(await game.locator("body").innerText(), /Sack: \d/);
    await shot(page, "The game from its start, and no screen to see");
  });

  await j.step("The setup for real devices, changed in Prepare", {
    goal: "With real devices chosen, Prepare has the setups of setup.ts. I change one there for tonight.",
    expect: "I see that mine differs from the file, and building again does not take it away.",
  }, async ({ shot }) => {
    await at.mode("Editor");
    j.allowed.push(/status of (404|409|503) .*\/api\/(host|root)$/);  // No device is connected.
    await command(page, "Build", "Real devices");
    await pressBuild(); await built();
    await at.mode("Prepare");
    await realRows.filter({ hasText: "Saturday harvest" }).waitFor({ state: "attached" });
    await shot(page, "Prepare for real devices, with none connected");
    // The panel with the setups is closed at first here, unlike with simulated devices.
    assert.ok(await realRows.first().isHidden());
    await real.getByRole("button", { name: "Set up", exact: true }).click();
    await realRows.first().waitFor();
    await shot(page, "The setup of setup.ts");
    await realForm(6);
    assert.match(await realRows.first().innerText(), /changed here/i);
    await shot(page, "Changed here");
    for (let i = 0; i < 2; ++i) await real.locator("#theme").click();
    await shot(page, "The same in dark colours");
    await real.locator("#theme").click();
    await edit("game.ts", source + "\n// Ready for the evening.\n");
    await pressBuild(); await built();
    await at.mode("Prepare");
    assert.equal(await realForm(), "stormLoss=6");
    assert.match(await realRows.first().innerText(), /changed here/i);
  });

  await j.step("Back to the file's setup", {
    goal: "I go back to what setup.ts says with the arrow.",
    expect: "It asks, as my change is lost.",
  }, async ({ shot }) => {
    await realRows.first().getByRole("button", { name: /^Back to the game’s setup/ }).click();
    await shot(page, "The arrow asks");
    await real.getByRole("alertdialog").getByRole("button").first().click();
    await realRows.first().getByText(/changed here/i).waitFor({ state: "detached" });
    assert.equal(await realForm(), "stormLoss=4");
    await shot(page, "The file's setup again");
  });

  await j.step("setup.ts changes under what Prepare changed", {
    goal: "I changed the setup in Prepare once more, and then setup.ts.",
    expect: "The file wins, and the page says that mine was dropped.",
  }, async ({ shot }) => {
    await realForm(6);
    await edit("setup.ts", replaced(organizer, ["stormLoss: 4", "stormLoss: 5"]));
    // The page says it at once and for some seconds only, while the author still looks at the Editor, where nothing is said.
    const said = real.locator("#notice", { hasText: "changed, so what was changed here was dropped." }).waitFor({ state: "attached", timeout: 120_000 });
    await pressBuild(); await built(); await said;
    await shot(page, "Built, in the Editor");
    await at.mode("Prepare");
    await shot(page, "Prepare right afterwards");
    assert.equal(await realForm(), "stormLoss=5");
    assert.doesNotMatch(await realRows.first().innerText(), /changed here/i);
  });
});
