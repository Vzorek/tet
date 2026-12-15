// From a finished game to running it: the author writes the organizer's setup, tries it, and plays the organizer's whole event with it on
// simulated devices: making ready, linking by hand, starting, watching, correcting, the schedule, a lasting storm, linking a playing device
// again, and the end (docs/setups.md, docs/admin.md). The organizer's screens are looked at on a phone too.
import assert from "node:assert/strict";
import { readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { journey, until } from "./journey.mjs";
import { app, smallTargets, typeFile, underlined } from "./app.mjs";
import { files, setup } from "./harvest.mjs";

const phone = { width: 390, height: 844 }, desk = { width: 1440, height: 900 };

await journey("rules-to-event", "From the rules to the event", async (j) => {
  let studio, page, game, at;
  const farmerState = () => game.locator(".box.pinned pre").first();
  /** The panel on the right: shown or not. */
  const panel = async (open) => {
    if ((await game.locator("#panel").isVisible()) !== open)
      await (await game.locator("#toggle-panel").isVisible() ? game.locator("#toggle-panel") : game.locator("#panel").getByRole("button", { name: "Close" })).click();
  };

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
    const row = game.locator("#setup-list .row", { hasText: "Saturday harvest" });
    await row.waitFor();
    await shot(page, "Prepare");
    // What plays is the scenario's; the game's own stands beside it.
    assert.match(await row.innerText(), /^1 · Saturday harvest/);
    assert.match(await game.locator("#setup-list .row").first().innerText(), /^2 · Scenario/);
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
    assert.match(await game.locator("#setup-list .row", { hasText: "Saturday harvest" }).innerText(), /^1 · Saturday harvest/);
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
    await game.locator("#setup-list .row", { hasText: "Saturday harvest" }).getByRole("button", { name: "Make ready" }).click();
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
    await game.getByRole("button", { name: "Devices", exact: true }).click();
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
    expect: "The warnings go as the counts come right, one comes when I link one farmer too many, and goes when I take that one back.",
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
    // Today taking a class back does not hold here: the page says "No class.", and the simulated box, which the scenario calls a farmer,
    // is a farmer again at once, without a word: Node::own_class falls back to the class a box declares. So one farmer too many stays, and the warning with it.
    for (const name of ["generic 0001", "generic 0004", "generic 0005", "generic 0006"]) await at.joined(name);
    await at.link("generic 0006", "");
    await at.asking.filter({ hasText: "Change class?" }).waitFor();
    await shot(page, "Taking its class back asks");
    await at.agree("Change");
    await game.locator("#notice", { hasText: "generic 0006: No class." }).waitFor();
    await shot(page, "The page says it has no class");
    await at.classOf("generic 0006", "farmer");
    await at.joined("generic 0006");
    await shot(page, "It is a farmer again");
    await counts.filter({ hasText: "farmer: 5 devices, it expects at most 4." }).waitFor();
  });

  await j.step("Start", {
    goal: "Five farmers are one too many, but they are all here: I start the game all the same.",
    expect: "It warns me once more, then runs; the bar says so at a glance.",
  }, async ({ shot }) => {
    await at.mode("Play");
    await at.press("Start");
    await at.asking.filter({ hasText: "farmer: 5 devices, it expects at most 4." }).waitFor();
    await shot(page, "The question, with the warning");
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
    await farmerState().filter({ hasText: '"grain"' }).waitFor();
    await panel(true);
    const steps = game.locator("#schedule-list .row");
    await steps.nth(1).waitFor();
    assert.match(await steps.first().innerText(), /1\. Game event/);
    assert.match(await steps.nth(1).innerText(), /2\. Pause/);
    await shot(page, "The map, a farmer's box and the schedule");
    // The button goes from the device's colours to light, then to dark, then back.
    await game.locator("#theme").click();
    await game.locator("#theme").click();
    await shot(page, "In dark colours");
    await game.locator("#theme").click();
  });

  await j.step("The storm, by the schedule and sooner", {
    goal: "The field is ready early: I bring the storm now instead of waiting for minute two, and let it last a minute longer.",
    expect: "I see that the next step is the storm, it asks, and the storm then shows with the time left.",
  }, async ({ shot }) => {
    await game.getByRole("button", { name: "Next step now" }).click();
    await at.asking.waitFor();
    await shot(page, "Next step now asks");
    await at.agree("Now");
    const lasting = game.locator("#schedule-list .row", { hasText: "Lasting event" });
    await lasting.waitFor();
    assert.match(await lasting.innerText(), /ends in [45]:\d\d of play/);
    await farmerState().filter({ hasText: '"storms": 1' }).waitFor();
    await shot(page, "The storm is on");
    await lasting.getByRole("button", { name: "A minute longer" }).click();
    await at.asking.waitFor();
    await shot(page, "A minute longer asks");
    await at.agree("Longer");
    await lasting.filter({ hasText: /ends in (5:[3-5]\d|6:0\d) of play/ }).waitFor();
    await shot(page, "It lasts a minute longer");
  });

  await j.step("On the phone, in the storm", {
    goal: "I walk out with my phone and look whether all is well.",
    expect: "The state of the game and the storm on top, with buttons for a thumb in the cold.",
  }, async ({ shot, text }) => {
    await page.setViewportSize(phone);
    await panel(false);
    await game.locator("#live-devices").waitFor({ state: "hidden" });
    await shot(page, "The map on a phone");
    text("What can be pressed there, smaller than 44 px either way", (await smallTargets(game)).join("\n"));
    await game.getByRole("button", { name: "Devices", exact: true }).click();
    await game.locator("#live-devices").waitFor();
    await shot(page, "Who plays, on a phone");
    text("What can be pressed there, smaller than 44 px either way", (await smallTargets(game)).join("\n"));
    await panel(true);
    await shot(page, "The schedule on a phone");
    text("What can be pressed there, smaller than 44 px either way", (await smallTargets(game)).join("\n"));
    const lasting = game.locator("#schedule-list .row", { hasText: "Lasting event" });
    await lasting.getByRole("button", { name: "End it now" }).click();
    await at.asking.waitFor();
    await shot(page, "Ending the storm asks");
    await at.agree("End it");
    await lasting.waitFor({ state: "detached" });
    await shot(page, "The storm is over");
    await panel(false);
  });

  await j.step("Pause, on the phone", {
    goal: "Somebody lost their grain by mistake: I pause.",
    expect: "One press and a question, and it is plain that the game stands still.",
  }, async ({ shot }) => {
    await at.press("Pause");
    await at.asking.waitFor();
    await shot(page, "Pausing asks");
    await at.agree("Pause");
    await game.locator("#bar.paused").waitFor();
    await shot(page, "Paused");
    await page.setViewportSize(desk);
    await game.locator("#live-devices").waitFor();
  });

  await j.step("Correct a value", {
    goal: "I give farmer A 40 grain.",
    expect: "A field for it in A's box, or a word on how to get there.",
  }, async ({ shot }) => {
    if (!await farmerState().count()) await at.row("A").click();
    await farmerState().waitFor();
    // A plain pause offers nothing to correct: the fields come with provisioning, a button of its own.
    assert.equal(await game.locator(".box.pinned form.values").count(), 0);
    await shot(page, "A's box in the pause: nothing to correct it with");
    await at.press("Provisioning");
    await at.asking.waitFor();
    await shot(page, "Provisioning asks");
    await at.agree("Provisioning");
    const grain = game.locator(".box.pinned form.values").getByLabel("grain").or(game.locator(".box.pinned form.values label:text-is('grain') + input"));
    await grain.first().waitFor();
    await grain.first().fill("40");
    await shot(page, "Forty, before the tick");
    await page.setViewportSize(phone);
    await shot(page, "The same on a phone");
    await page.setViewportSize(desk);
    await game.locator(".box.pinned form.values").getByRole("button", { name: "Set" }).click();
    await farmerState().filter({ hasText: '"grain": 40' }).waitFor();
    await shot(page, "Set");
    await at.press("End provisioning");
    await shot(page, "Ending it asks");
    await at.asking.getByRole("button").first().click();
    await game.locator("#tools").getByRole("button", { name: "Resume", exact: true }).and(game.locator("[aria-disabled=false]")).waitFor();
  });

  await j.step("Go on", {
    goal: "I let the game go on, with a better crop after the storm.",
    expect: "A keeps the 40, and the new crop counts.",
  }, async ({ shot }) => {
    await at.press("Resume");
    await at.agree("Resume");
    await game.locator("#bar.running").waitFor();
    await panel(true);
    const crop = game.locator("#param-list input").first();
    await crop.fill("8");
    await crop.press("Enter");
    await game.locator("#notice", { hasText: "crop: 5 → 8." }).waitFor();
    assert.match(await farmerState().innerText(), /"grain": (3|4)\d/);
    await shot(page, "It runs again; crop is 8");
  });

  await j.step("Link a playing device again", {
    goal: "A farmer's box goes to the mill's keeper: I make generic 0005 a mill while everybody plays.",
    expect: "It asks and says what is lost, and the list then shows two mills, with a warning.",
  }, async ({ shot }) => {
    await at.mode("Prepare");
    await at.link("generic 0005", "mill");
    await at.asking.filter({ hasText: "Change class?" }).waitFor();
    await shot(page, "It asks what is lost");
    await at.agree("Change");
    await game.locator("#give .counts", { hasText: "mill: 2 devices, it expects at most 1." }).waitFor();
    await shot(page, "Two mills");
    await at.mode("Play");
    await game.locator("#bar.running").waitFor();
    // Prepare shows what was asked for; the box itself is a mill once it has joined again.
    await game.locator("#live-devices li", { hasText: "generic 0005" }).filter({ hasText: "flour=0" }).waitFor({ timeout: 60_000 });
    await shot(page, "Back in Play");
  });

  await j.step("The end", {
    goal: "The day is over: I do the last step, the pause, and read who has what.",
    expect: "The game stands, and the result is there to read.",
  }, async ({ shot, text }) => {
    await panel(true);
    const next = game.getByRole("button", { name: /^Next step now/ });
    await until(async () => (await next.getAttribute("aria-disabled")) !== "true", "the pause prepared");
    await next.click();
    await at.asking.waitFor();
    await shot(page, "The last step asks");
    await at.agree("Now");
    await game.locator("#bar.paused").waitFor();
    await shot(page, "The end: the result in the list");
    const result = await game.locator("#live-devices").innerText();
    text("The list, as the result", result);
    assert.match(result, /flour=\d+/);
    assert.match(result, /grain=\d+/);
    await page.setViewportSize(phone);
    await panel(false);
    await game.getByRole("button", { name: "Devices", exact: true }).click();
    await shot(page, "The result on a phone");
  });

  await j.step("The organizer's own page, without a root", {
    goal: "On the day, the organizer opens the admin page on a phone before the root is plugged in.",
    expect: "The page says what to do first.",
  }, async ({ shot, text }) => {
    // Without a root, the page's requests for it fail, and the browser writes each of them in its console.
    j.allowed.push(/status of (409|503) .*\/api\/(host|root)$/);
    const organizer = await j.page({ viewport: phone, hasTouch: true, isMobile: true });
    await organizer.goto(/Admin: (\S+)/.exec(studio.output())[1]);
    await organizer.locator("body[data-ready]").waitFor();
    await organizer.locator("#bar-game", { hasText: "Connecting" }).waitFor({ state: "detached", timeout: 60_000 });
    await shot(organizer, "The admin page opens");
    text("What can be pressed there, smaller than 44 px either way", (await smallTargets(organizer)).join("\n"));
    await organizer.getByRole("link", { name: /^(Play|Done setting up)/ }).click();
    await organizer.locator("#bar:not(.setting)").waitFor();
    await shot(organizer, "Play, without a root");
  });
});
