import { existsSync } from "node:fs";
import { mkdir, readFile, rm, writeFile } from "node:fs/promises";
import { createServer } from "node:net";
import { join } from "node:path";
import { journey, until } from "./journey.mjs";
import { answer, assert, build, copy, download, file, line, menu, mode, open, paste, play, problems, real, refusedSave, result, saved, says, simulated, typeAfter } from "./hands.mjs";

// The local tool and the browser on one folder (docs/tet.md#tet-studio-folder, docs/tutorial.md#studio): the author edits in Studio and
// beside it, builds and tests in both, and stops and starts `tet` under the open page.
await journey("terminal-and-browser", "The terminal and the browser on one folder", async (j) => {
  const at = (name) => join(j.folder, name);
  const onDisk = (name) => readFile(at(name), "utf8");
  /** An edit in another editor: `from` becomes `to` in the file. */
  const edit = async (name, from, to) => {
    const before = await onDisk(name);
    assert.ok(before.includes(from), `${name} has ${from}`);
    await writeFile(at(name), before.replace(from, to));
  };
  const status = (page) => page.locator("#status").innerText();
  const errorsOf = (made) => result(made).diagnostics.filter((d) => d.category === "error").map((d) => `${d.file.replace(/^\//, "")}:${d.line}:${d.column} ${d.code}`);
  let studio, page;

  await j.step("Looking for the way in", {
    goal: "Learn the command, and make a game in a folder of mine.",
    expect: "Each wrong try says what is wrong and what to do; the right one makes the game.",
  }, async ({ text }) => {
    const help = j.tet("--help");
    assert.match(help.stdout, /init <directory>/);
    text("tet --help", help.stdout);
    for (const [args, said] of [[["help"], /Unknown command: help/], [["biuld", "my-game"], /Unknown command: biuld/]]) {
      const refused = j.tet(...args);
      assert.equal(refused.status, 1);
      assert.match(refused.stderr, said);
      text(`tet ${args.join(" ")}`, refused.stderr);
    }
    await mkdir(join(j.base, "notes"));
    await writeFile(join(j.base, "notes/shopping.txt"), "rope\n");
    const full = j.tet("init", "notes");
    assert.equal(full.status, 1);
    assert.match(full.stderr, /is not empty; it has shopping\.txt/);
    text("tet init notes, where notes has a file", full.stderr);
    const made = j.tet("init", "my-game");
    assert.equal(made.status, 0, made.stderr);
    assert.ok(existsSync(at("game.ts")));
    text("tet init my-game", made.stdout);
    for (const args of [["my-gmae"], ["notes"]]) {
      const wrong = await j.refused("studio", ...args);
      assert.equal(wrong.status, 1);
      text(`tet studio ${args[0]}, ${args[0] === "notes" ? "a folder without a game" : "a folder that is not there"}`, wrong.output);
      const built = j.tet("build", ...args);
      assert.equal(result(built).ok, false);
      text(`tet build ${args[0]}`, built.stdout);
    }
  });

  await j.step("Studio on the folder", {
    goal: "See my game's files in the browser.",
    expect: "The app opens; the pen leads to the files that are in the folder.",
  }, async ({ shot, text }) => {
    studio = await j.serve("studio", "my-game");
    text("tet studio my-game", studio.output());
    page = await j.page();
    await page.goto(studio.url);
    await page.locator("#play:enabled").waitFor();
    await shot(page, "as it opens");
    await mode(page, "Editor");
    await file(page, "player-generic.ts").waitFor();
    for (const name of ["game.ts", "scenario.json", "setup.ts"]) await file(page, name).waitFor();
    await open(page, "player-generic.ts");
    await says(page, "Saved to disk.");
    await shot(page, "the Editor, with a file open");
  });

  await j.step("A file edited in another editor", {
    goal: "Change a word on the player's screen in my own editor, and go on in Studio with it.",
    expect: "Studio says that the folder changed, and how to take it; then shows the new text.",
  }, async ({ shot }) => {
    await edit("player-generic.ts", "Discoveries: ", "Found: ");
    await says(page, "Files changed on disk. File → Reload from disk shows them.");
    assert.equal(await line(page, "Discoveries: ").count(), 1);
    await shot(page, "Studio says so; the open file is still the old one");
    await menu(page, "File", "Reload from disk");
    await says(page, "Saved to disk.");
    // Today it closes the files that were open, and opens game.ts.
    await page.locator("#file-name").filter({ hasText: /^game\.ts$/ }).waitFor();
    await shot(page, "right after Reload from disk");
    await open(page, "player-generic.ts");
    await line(page, "Found: ").waitFor();
    await shot(page, "the file, as it is on disk");
    await says(page, "Saved to disk.");
  });

  await j.step("Only looked at another file", {
    goal: "Read another file while the folder has changed. I type nothing.",
    expect: "The same note as before: nothing of mine is unsaved.",
  }, async ({ shot, text }) => {
    // Opening a file saves the project (onActive in studio/src/workbench.ts), which the changed folder refuses.
    j.allowed.push(/409 \(Conflict\).*\/api\/tet\/project$/);
    await edit("game-generic.ts", '"Playing"', '"Go!"');
    await says(page, "Files changed on disk.");
    // Today: "Save failed", though nothing was edited, and Reload asks whether to discard edits that nobody made.
    await refusedSave(page, () => open(page, "setup.ts"));
    await shot(page, "after opening setup.ts");
    const asked = answer(page, true);
    await menu(page, "File", "Reload from disk");
    text("Reload from disk asks", await asked);
    await says(page, "Saved to disk.");
    await open(page, "game-generic.ts");
    await line(page, "Go!").waitFor();
    await says(page, "Saved to disk.");
  });

  await j.step("The terminal and Studio on a good game", {
    goal: "Know that the game is sound, in whichever I have at hand.",
    expect: "Both build it, with the same size and the same remark; the test says what the changed word broke.",
  }, async ({ shot, text }) => {
    const built = j.tet("build", "my-game");
    assert.equal(built.status, 0, built.stdout + built.stderr);
    const said = result(built);
    assert.equal(said.ok, true);
    text("tet build my-game", built.stdout);
    assert.equal(await build(page), "built");
    await page.locator("#diagnostics").filter({ hasText: `package ${said.sizes.total} of 65536 bytes` }).waitFor();
    assert.equal((await problems(page)).length, said.diagnostics.length);
    await shot(page, "Studio's build");
    const test = j.tet("test", "my-game");
    assert.equal(test.status, 1, "expectations.json still has the old word");
    assert.equal(result(test).failures.length, 2);
    text("tet test my-game", test.stdout);
  });

  await j.step("What the test expects, changed in Studio", {
    goal: "Tell the test the new word, without leaving the browser.",
    expect: "Studio saves by itself; the test passes.",
  }, async ({ shot, text }) => {
    await open(page, "expectations.json");
    await paste(page, (await onDisk("expectations.json")).replaceAll("Discoveries: ", "Found: "));
    await until(async () => (await onDisk("expectations.json")).includes("Found: "), "Studio to save");
    await says(page, "Saved to disk.");
    await shot(page, "saved");
    const test = j.tet("test", "my-game");
    assert.equal(test.status, 0, test.stdout);
    text("tet test my-game", test.stdout);
  });

  await j.step("The terminal and Studio on a broken game", {
    goal: "Find the mistake I just typed.",
    expect: "Studio and the terminal name the same mistake at the same place, and the test does not run.",
  }, async ({ shot, text }) => {
    await open(page, "game.ts");
    await says(page, "Saved to disk.");
    await typeAfter(page, 'name: "player"', " colour: 3,");
    await until(async () => (await onDisk("game.ts")).includes("colour: 3"), "Studio to save");
    assert.equal(await build(page), "failed");
    const shown = (await problems(page)).filter((one) => one.startsWith("ERROR"));
    await shot(page, "Studio's build failed");
    const built = j.tet("build", "my-game");
    assert.equal(built.status, 1);
    text("tet build my-game", built.stdout);
    const said = errorsOf(built);
    assert.ok(said.length > 0);
    assert.deepEqual(shown.map((one) => one.match(/· (\S+) · (\S+)/).slice(1).join(" ")), said);
    const test = j.tet("test", "my-game");
    assert.equal(test.status, 1);
    assert.deepEqual(errorsOf(test), said);
    text("tet test my-game", test.stdout);
    await page.locator("#build-problems").getByRole("button").first().click();
    await page.keyboard.press("Escape");
    await line(page, "colour: 3").click();
    await page.keyboard.press("End");
    for (const _ of " colour: 3,") await page.keyboard.press("Backspace");
    await until(async () => !(await onDisk("game.ts")).includes("colour: 3"), "Studio to save");
    assert.equal(await build(page), "built");
    await shot(page, "mended");
  });

  await j.step("A scenario that does not fit the game", {
    goal: "Find out why the game does not play: a class is misspelt in scenario.json.",
    expect: "Both say which device has a class that the game does not have.",
  }, async ({ shot, text }) => {
    const good = await onDisk("scenario.json");
    await open(page, "scenario.json");
    await paste(page, good.replace('"className": "player"', '"className": "plyaer"'));
    await until(async () => (await onDisk("scenario.json")).includes("plyaer"), "Studio to save");
    await page.getByRole("button", { name: "Build and run", exact: true }).click();
    await page.locator("#build-state[data-state=failed]").waitFor({ timeout: 60_000 });
    await shot(page, "▶ in Studio");
    const test = j.tet("test", "my-game");
    assert.equal(test.status, 1);
    text("tet test my-game", test.stdout);
    await paste(page, good);
    await until(async () => (await onDisk("scenario.json")) === good, "Studio to save");
  });

  await j.step("Edited on both sides", {
    goal: "I changed a rule in the terminal and forgot it; now I type in Studio.",
    expect: "Studio does not write over the other change, and says what I can do.",
  }, async ({ shot, text }) => {
    await open(page, "game.ts");
    await says(page, "Saved to disk.");
    await edit("game.ts", "discoveries.add(1)", "discoveries.add(2)");
    await refusedSave(page, () => typeAfter(page, "What the whole game shares", " MINE"));
    await shot(page, "as the save is refused");
    // Two seconds later the note is the one of a folder that changed while nothing was edited here.
    await says(page, "Files changed on disk. File → Reload from disk shows them.");
    await shot(page, "two seconds later");
    assert.ok((await onDisk("game.ts")).includes("add(2)") && !(await onDisk("game.ts")).includes("MINE"));
    await page.keyboard.press("ControlOrMeta+S");
    await page.locator("#status").filter({ hasText: "Project changed on disk" }).waitFor();
    await shot(page, "after Ctrl+S");
    const asked = answer(page, false);
    await menu(page, "File", "Reload from disk");
    text("File → Reload from disk asks", await asked);
    await line(page, "MINE").waitFor();
  });

  await j.step("Two versions of one game", {
    goal: "Build while the two differ.",
    expect: "It is clear that Studio builds what it shows, and the terminal what is in the folder.",
  }, async ({ shot, text }) => {
    assert.equal(await build(page), "built");
    await shot(page, "Studio builds its own text");
    const built = j.tet("build", "my-game");
    assert.equal(built.status, 0, built.stdout + built.stderr);
    text("tet build my-game", built.stdout);
  });

  await j.step("Out of it: mine", {
    goal: "Keep what I typed in Studio, and drop the other change.",
    expect: "With the folder as it was, Studio saves.",
  }, async ({ shot }) => {
    // Studio has no button for it: the author puts the folder back by hand, as `git checkout` would.
    await edit("game.ts", "discoveries.add(2)", "discoveries.add(1)");
    await page.keyboard.press("ControlOrMeta+S");
    await until(async () => (await onDisk("game.ts")).includes("MINE"), "Studio to save");
    await says(page, "Saved to disk.");
    // Today the error of the Ctrl+S before stays beside "Saved to disk.".
    assert.match(await status(page), /Project changed on disk/);
    await shot(page, "saved");
  });

  await j.step("Out of it: both", {
    goal: "Take the other change, and put mine back into it.",
    expect: "What I typed is in a file that I can open, then in the game again.",
  }, async ({ shot, text }) => {
    await edit("game.ts", "discoveries.add(1)", "discoveries.add(3)");
    await refusedSave(page, () => typeAfter(page, "MINE", " TOO"));
    const exported = await download(page, "File", "Export project file");
    assert.match(JSON.parse(exported.text).files["game.ts"], /MINE TOO/);
    text(`File → Export project file downloads ${exported.name}`, exported.text.slice(0, 600) + "…");
    // Nothing in this Studio opens that file again: "Open project file…" is for the projects of a browser.
    await page.getByRole("menuitem", { name: "File", exact: true }).click();
    await page.getByRole("menuitem", { name: "Reload from disk" }).waitFor();
    assert.equal(await page.getByRole("menuitem", { name: "Open project file…" }).isVisible(), false);
    await shot(page, "the File menu, with nothing to open the exported file");
    await page.keyboard.press("Escape");
    const mine = await copy(page);
    assert.match(mine, /MINE TOO/);
    const asked = answer(page, true);
    await menu(page, "File", "Reload from disk");
    await asked;
    await says(page, "Saved to disk.");
    await line(page, "add(3)").waitFor();
    assert.equal(await line(page, "MINE TOO").count(), 0);
    await shot(page, "the other change, without mine");
    await typeAfter(page, "MINE", " TOO");
    await until(async () => /MINE TOO[^]*add\(3\)/.test(await onDisk("game.ts")), "both to be on disk");
    await says(page, "Saved to disk.");
  });

  await j.step("Files added, renamed and deleted", {
    goal: "Move a piece of the game to a file of its own, from either side.",
    expect: "Each side sees the other's files.",
  }, async ({ shot, text }) => {
    await mkdir(at("lib"));
    await writeFile(at("lib/words.ts"), 'export const found = "Found: ";\n');
    await writeFile(at("ideas.ts"), "export {};\n");
    await says(page, "Files changed on disk.");
    await menu(page, "File", "Reload from disk");
    await file(page, "ideas.ts").waitFor();
    await file(page, "lib").click();
    await file(page, "words.ts").waitFor();
    await shot(page, "the files that the terminal added");
    await says(page, "Saved to disk.");
    // Renamed in Studio.
    await file(page, "ideas.ts").click();
    await page.keyboard.press("F2");
    await page.locator("#files").getByRole("textbox").fill("plans.ts");
    await page.keyboard.press("Enter");
    await until(() => existsSync(at("plans.ts")) && !existsSync(at("ideas.ts")), "the folder to have the new name");
    await says(page, "Saved to disk.");
    // Added in Studio.
    await page.locator("#files").getByRole("button", { name: "New File..." }).click();
    await page.locator("#files").getByRole("textbox").fill("teams.ts");
    await page.keyboard.press("Enter");
    await until(() => existsSync(at("teams.ts")), "the new file");
    await says(page, "Saved to disk.");
    await shot(page, "renamed and added in Studio");
    // Deleted in Studio.
    await file(page, "plans.ts").click();
    await page.keyboard.press("Delete");
    await page.getByRole("button", { name: "Delete", exact: true }).waitFor();
    await shot(page, "Studio asks before it deletes");
    await page.getByRole("button", { name: "Delete", exact: true }).click();
    await until(() => !existsSync(at("plans.ts")), "the file to go");
    await says(page, "Saved to disk.");
    // Deleted beside Studio, while it is open there.
    await open(page, "teams.ts");
    await says(page, "Saved to disk.");
    await rm(at("teams.ts"));
    await rm(at("lib"), { recursive: true });
    await says(page, "Files changed on disk.");
    await shot(page, "the open file is gone from the folder");
    await menu(page, "File", "Reload from disk");
    await file(page, "teams.ts").waitFor({ state: "hidden" });
    await says(page, "Saved to disk.");
    await shot(page, "after Reload from disk");
    assert.equal(existsSync(at("teams.ts")), false);
    const built = j.tet("build", "my-game");
    assert.equal(built.status, 0, built.stdout);
  });

  await j.step("What the app should remember", {
    goal: "Prepare the game, look at the real devices, and leave it so.",
    expect: "The setup keeps the name I gave it; without a board, the page says so.",
  }, async ({ shot }) => {
    await play(page);
    const game = simulated(page);
    await game.locator("#map-field .dot").nth(2).waitFor();
    await shot(page, "it plays");
    await mode(page, "Prepare");
    await game.locator("#setup-list").getByRole("button", { name: /^More: my-game/ }).click();
    await game.getByRole("button", { name: "Edit setup" }).click();
    await game.getByRole("textbox", { name: "Setup name" }).fill("Saturday trail");
    await game.getByRole("button", { name: "Save setup" }).click();
    // "changed here", with the way back to the game's setup (docs/app.md#setups-changed-in-prepare), does not come on simulated devices.
    await game.locator("#setup-list").getByText("Without the last change").waitFor();
    assert.equal(await game.locator("#setup-list").getByText("changed here").count(), 0);
    await shot(page, "the setup, changed in Prepare");
    // Without a board, /api/root says so with 503.
    j.allowed.push(/503 \(Service Unavailable\).*\/api\/root$/);
    await page.getByRole("button", { name: "Target" }).click();
    await page.getByRole("menuitemradio", { name: "Real devices" }).click();
    await real(page).locator("body[data-ready]").waitFor();
    await real(page).getByText("No device at the USB answers. Connect one.").waitFor();
    await shot(page, "real devices, with none at the USB");
  });

  await j.step("A second tet on the folder", {
    goal: "Start it again in another terminal, having forgotten the first.",
    expect: "It refuses, says which one runs and where to open it.",
  }, async ({ text }) => {
    for (const kind of ["studio", "root"]) {
      const second = await j.refused(kind, "my-game", ...(kind === "root" ? ["--listen", "0"] : []));
      assert.equal(second.status, 1);
      assert.match(second.output, /^tet studio \(process \d+, at http:\/\/127\.0\.0\.1:\d+\) uses this folder already/);
      text(`tet ${kind} my-game`, second.output);
    }
  });

  await j.step("tet stopped under the page", {
    goal: "I closed the terminal, and go on in the page.",
    expect: "The page says that tet has stopped, and that what I type is not saved.",
  }, async ({ shot, text }) => {
    j.allowed.push(/ERR_CONNECTION_REFUSED/, /Failed to fetch/, /ERR_EMPTY_RESPONSE|ERR_CONNECTION_RESET/);
    await studio.stop();
    text("tet studio, stopped with Ctrl+C", studio.output());
    await until(async () => /fetch/.test(await saved(page).textContent()), "the page to notice");
    await shot(page, "in Prepare, on real devices");
    await mode(page, "Editor");
    await shot(page, "in the Editor");
    await open(page, "game.ts");
    await typeAfter(page, "MINE", " LATER");
    await says(page, "Failed to fetch");
    await shot(page, "after typing");
    assert.ok(!(await onDisk("game.ts")).includes("LATER"));
  });

  let again;
  await j.step("tet started again", {
    goal: "Start it again and go on where I was.",
    expect: "The same address; the page recovers, and saves what I typed.",
  }, async ({ shot, text }) => {
    j.allowed.push(/401 \(Unauthorized\)/);
    again = await j.serve("studio", "my-game");
    text("tet studio my-game", again.output());
    const port = (url) => new URL(url).port;
    assert.equal(port(again.url), port(studio.url));
    // Today the page does not recover: each start has another access token, which only the new address holds.
    await says(page, "Missing Studio access token");
    await page.keyboard.press("ControlOrMeta+S");
    await page.locator("#status").filter({ hasText: "Missing Studio access token" }).waitFor();
    await shot(page, "the page that was open, after Ctrl+S");
    assert.ok(!(await onDisk("game.ts")).includes("LATER"));
  });

  let fresh;
  await j.step("The address it printed", {
    goal: "Open the new address beside the old page, and bring over what I typed.",
    expect: "The app is as I left it: real devices, my setup, and the simulation's workspace.",
  }, async ({ shot, text }) => {
    const mine = await copy(page);
    fresh = await j.tab(page.context());
    await fresh.goto(again.url);
    await real(fresh).locator("body[data-ready]").waitFor();
    await shot(fresh, "a new tab on the new address");
    assert.match(await fresh.locator("#target").getAttribute("title"), /Real devices/);
    await mode(fresh, "Editor");
    await open(fresh, "game.ts");
    await paste(fresh, mine);
    await until(async () => (await onDisk("game.ts")).includes("LATER"), "the new page to save");
    await says(fresh, "Saved to disk.");
    // The old page reloaded: it asks first, and cannot load the project.
    const asked = answer(page, true);
    await page.reload();
    await asked;
    await page.locator("#play").waitFor();
    await mode(page, "Editor");
    await page.locator("#status").filter({ hasText: "Missing Studio access token" }).waitFor();
    text("the old page's files after a reload", await page.locator("#files").innerText());
    await shot(page, "the old page, reloaded");
    await page.close();
    page = fresh;
    await page.getByRole("button", { name: "Target" }).click();
    await page.getByRole("menuitemradio", { name: "Simulated devices" }).click();
    await play(page);
    await mode(page, "Prepare");
    await simulated(page).locator("#setup-list").getByText("Saturday trail").first().waitFor();
    await shot(page, "played again: my setup is still there");
  });

  await j.step("Two tabs on one project", {
    goal: "Keep the rules open in one tab and the screens in another.",
    expect: "What I type in one, the other says it has not.",
  }, async ({ shot }) => {
    const other = await j.tab(page.context());
    await other.goto(again.url);
    await other.locator("#play:enabled").waitFor();
    await mode(other, "Editor");
    await open(other, "player-generic.ts");
    await says(other, "Saved to disk.");
    await mode(page, "Editor");
    await open(page, "game.ts");
    await says(page, "Saved to disk.");
    await typeAfter(other, "Found: ", " // second tab");
    await until(async () => (await onDisk("player-generic.ts")).includes("second tab"), "the second tab to save");
    await says(page, "Files changed on disk.");
    await shot(page, "the first tab");
    await refusedSave(page, () => typeAfter(page, "MINE", " FIRST TAB"));
    await shot(page, "the first tab, typed in all the same");
    assert.ok(!(await onDisk("game.ts")).includes("FIRST TAB"));
    // Different files, yet neither is merged: the author takes the other tab's change, and types again.
    const asked = answer(page, true);
    await menu(page, "File", "Reload from disk");
    await asked;
    await says(page, "Saved to disk.");
    await typeAfter(page, "MINE", " FIRST TAB");
    await until(async () => (await onDisk("game.ts")).includes("FIRST TAB"), "the first tab to save");
    await other.close();
  });

  await j.step("An address of my own choice", {
    goal: "Serve it at a port that another program has.",
    expect: "It says that the port is taken.",
  }, async ({ text }) => {
    await again.stop();
    const taken = createServer();
    await new Promise((done) => taken.listen(0, "127.0.0.1", done));
    const port = String(taken.address().port);
    try {
      for (const kind of ["studio", "root"]) {
        const refused = await j.refused(kind, "my-game", "--listen", port);
        assert.equal(refused.status, 1);
        assert.match(refused.output, /EADDRINUSE/);
        text(`tet ${kind} my-game --listen ${port}`, refused.output);
      }
      const wrong = await j.refused("studio", "my-game", "--listen", "eighty");
      assert.equal(wrong.status, 1);
      text("tet studio my-game --listen eighty", wrong.output);
    } finally {
      taken.close();
    }
  });
});
