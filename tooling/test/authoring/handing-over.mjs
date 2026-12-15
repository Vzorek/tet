import { mkdir, readFile, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { journey, until } from "./journey.mjs";
import { answer, assert, build, download, file, line, menu, mode, open, play, result, says, simulated } from "./hands.mjs";

// A game passed on as a bundle (docs/setups.md#bundles, docs/app.md#bundles): its author makes the file, an organizer opens it in a browser
// of their own, prepares and plays it on simulated devices, changes it and passes it on; and files that are no good bundle.
await journey("handing-over", "Handing a game over", async (j) => {
  const at = (name) => join(j.folder, name);
  const sent = (name) => join(j.base, name);
  const edit = async (name, ...changes) => {
    let text = await readFile(at(name), "utf8");
    for (const [from, to] of changes) {
      assert.ok(text.includes(from), `${name} has ${from}`);
      text = text.replace(from, to);
    }
    await writeFile(at(name), text);
  };
  /** `tet bundle`, its file kept as `name`: what the command said, and what the file holds. */
  const bundled = async (name, ...args) => {
    const made = j.tet("bundle", "my-game", ...args);
    assert.equal(made.status, 0, made.stdout);
    const source = await readFile(at(".tet/game.tet-bundle"), "utf8");
    await writeFile(sent(name), source);
    return { said: made.stdout, source, holds: JSON.parse(source) };
  };
  const readable = (source) => JSON.stringify({ ...JSON.parse(source), game: "…" }, null, 1);
  /** Chooses the file `name` in the dialog that `press` opens. */
  const choose = async (page, press, name) => {
    const [chooser] = await Promise.all([page.waitForEvent("filechooser"), press()]);
    await chooser.setFiles(sent(name));
  };
  const fromFile = (game) => game.getByTitle("Install a game from a file, or open a bundle").filter({ visible: true }).first();
  const inEditor = (page, name) => choose(page, () => menu(page, "File", "Open bundle…"), name);
  const inPrepare = (page, name) => choose(page, () => fromFile(simulated(page)).click(), name);
  const question = (game) => game.locator(".ask[role=alertdialog]");
  const ready = (game, name) => game.locator("#bar").filter({ hasText: new RegExp(name + ".* is ready") }).waitFor({ timeout: 60_000 });
  const row = (game, name) => game.locator("#setup-list .row").filter({ hasText: name }).first();
  const dot = (game, name) => game.locator(`#map-field .dot[aria-label^="${name}"]`);
  let studio, author, club, organizer, friend;

  await j.step("A game worth passing on", {
    goal: "Finish a game with two setups, one for the afternoon and one for the evening.",
    expect: "It builds, with both.",
  }, async ({ shot }) => {
    assert.equal(j.tet("init", "my-game").status, 0);
    await edit("game.ts", ["number }", "number, setup }"], ['name: "player",', 'name: "player",\n  params: { step: setup.number({ min: 1, max: 9 }) },'],
      ["discoveries.add(1)", "discoveries.add(player.params.step)"]);
    await edit("setup.ts", ["Discovery trail", "Afternoon"], ['linkByName("A")', 'linkByName("A", { step: 2 })'],
      ['linkByName("B")', 'linkByName("B", { step: 1 })'], ["linkManually()", "linkManually({}, { step: 1 })"]);
    const setup = await readFile(at("setup.ts"), "utf8");
    await mkdir(at("setups"));
    await writeFile(at("setups/evening.ts"), setup.replaceAll('"./', '"../').replace("number: 1", "number: 2").replace("Afternoon", "Evening").replace("step: 2", "step: 5"));
    studio = await j.serve("studio", "my-game");
    author = await j.page();
    await author.goto(studio.url);
    await author.locator("#play:enabled").waitFor();
    await mode(author, "Editor");
    await file(author, "setups").waitFor();
    await open(author, "setup.ts");
    assert.equal(await build(author), "built");
    await shot(author, "built, with two setups");
  });

  await j.step("The bundle", {
    goal: "Get one file that I can send.",
    expect: "The command says where the file is; Studio exports the very same.",
  }, async ({ shot, text }) => {
    const { said, source, holds } = await bundled("both.tet-bundle");
    // Today the command does not name the file it wrote.
    assert.ok(!said.includes("tet-bundle"));
    text("tet bundle my-game", said);
    assert.deepEqual(holds.setups.map((one) => [one.number, one.name, !!one.ready]), [[1, "Afternoon", true], [2, "Evening", false]]);
    text("the file, without the game's bytes", readable(source));
    await author.getByRole("menuitem", { name: "File", exact: true }).click();
    await author.getByRole("menuitem", { name: "Export bundle" }).click();
    await author.getByRole("menuitem", { name: "Game and its setups" }).waitFor();
    await shot(author, "File → Export bundle");
    await author.keyboard.press("Escape");
    await author.keyboard.press("Escape");
    const exported = await download(author, "File", "Export bundle", "Game and its setups");
    assert.equal(exported.name, "my-game.tet-bundle");
    assert.equal(exported.text, source);
    const alone = await bundled("alone.tet-bundle", "--game-only");
    assert.deepEqual(alone.holds.setups, []);
    text("the file of tet bundle --game-only", readable(alone.source));
    await author.close();
    await studio.stop();
  });

  await j.step("An organizer with nothing but the file", {
    goal: "Open the file that I was sent. I have no game of my own.",
    expect: "tet takes the file, or says what to do with it.",
  }, async ({ text }) => {
    await mkdir(join(j.base, "empty"));
    // Today none of them opens a bundle: it takes a project, also where none is needed, as for tet root.
    for (const [kind, ...args] of [["studio", "both.tet-bundle"], ["studio", "empty"], ["root", "empty", "--listen", "0"]]) {
      const refused = await j.refused(kind, ...args);
      assert.equal(refused.status, 1);
      text(`tet ${kind} ${args.join(" ")}`, refused.output);
    }
    const made = j.tet("init", "club");
    assert.equal(made.status, 0);
    text("tet init club", made.stdout);
  });

  await j.step("Opening it in the app", {
    goal: "See the game that I was sent.",
    expect: "A question, then the game with its setups, ready to start.",
  }, async ({ shot, text }) => {
    club = await j.serve("studio", "club");
    organizer = await j.page();
    await organizer.goto(club.url);
    await organizer.locator("#stage-empty").waitFor();
    await shot(organizer, "the app as it opens, in Prepare: no word of a bundle");
    await mode(organizer, "Editor");
    await organizer.getByRole("menuitem", { name: "File", exact: true }).click();
    await organizer.getByRole("menuitem", { name: "Open bundle…" }).waitFor();
    await shot(organizer, "Open bundle… is in the Editor's File menu");
    await organizer.keyboard.press("Escape");
    const asked = answer(organizer, true);
    await inEditor(organizer, "both.tet-bundle");
    text("it asks", await asked);
    const game = simulated(organizer);
    await ready(game, "Afternoon");
    await row(game, "Evening").waitFor();
    await dot(game, "A").waitFor();
    // Both devices join in a moment.
    await game.getByText(/^player · 2$/).waitFor();
    assert.equal(await organizer.locator("#mode-prepare").getAttribute("aria-checked"), "true");
    await shot(organizer, "opened");
  });

  await j.step("Trying it", {
    goal: "Start it and press a player's button, to see how it plays.",
    expect: "A discovers, and gets two a time.",
  }, async ({ shot, text }) => {
    const game = simulated(organizer);
    await mode(organizer, "Play");
    await game.getByRole("button", { name: "Start", exact: true }).click();
    await question(game).waitFor();
    await shot(organizer, "it asks before it starts");
    await question(game).getByRole("button", { name: "Start" }).click();
    await game.locator("#bar.running").waitFor();
    await dot(game, "A").click();
    const box = game.locator(".box.pinned");
    await box.locator("pre").first().filter({ hasText: /\d/ }).waitFor();
    // Today a bundle's devices have no buttons and no players, and its values no names: the game runs, and nothing can happen in it.
    assert.equal(await box.getByRole("button", { name: "discover" }).count(), 0);
    assert.match(await box.locator("pre").first().innerText(), /"\d+":/);
    await game.getByText("Values have no names: add the names file.").waitFor();
    text("A's box", await box.innerText());
    await shot(organizer, "A's box");
  });

  await j.step("Making it my own", {
    goal: "Call the evening's setup as we call it, have it ready for the evening, and pass it all on.",
    expect: "It says what I changed, with a way back; the new file has both.",
  }, async ({ shot, text }) => {
    const game = simulated(organizer);
    await mode(organizer, "Prepare");
    await game.getByRole("button", { name: /^More: Evening/ }).click();
    await shot(organizer, "what can be done with a setup");
    await game.getByRole("button", { name: "Edit setup" }).click();
    await game.getByRole("textbox", { name: "Setup name" }).fill("Night race");
    await game.getByRole("button", { name: "Save setup" }).click();
    await row(game, "Night race").getByText("changed here").waitFor();
    await shot(organizer, "changed");
    await row(game, "Night race").getByRole("button", { name: "Make ready" }).click();
    // Afternoon still runs, so the other is only prepared, and the page says so.
    await game.locator("#notice").filter({ hasText: /^Prepared\. Afternoon.* goes on\.$/ }).waitFor();
    text("Make ready says", await game.locator("#notice").innerText());
    await shot(organizer, "made ready, while the other runs");
    await game.getByRole("button", { name: /^More: Night race/ }).first().click();
    const [given] = await Promise.all([organizer.waitForEvent("download"), game.getByRole("button", { name: /^Export bundle/ }).click()]);
    assert.equal(given.suggestedFilename(), "my-game.tet-bundle");
    const source = await readFile(await given.path(), "utf8"), { game: bytes, setups } = JSON.parse(source);
    assert.equal(bytes, JSON.parse(await readFile(sent("both.tet-bundle"), "utf8")).game, "the game is the one that came");
    assert.deepEqual(setups.map((one) => [one.name, one.prepared?.name]), [["Afternoon", undefined], ["Evening", "Night race"]]);
    text("the file, without the game's bytes", readable(source));
    await writeFile(sent("changed.tet-bundle"), source);
  });

  await j.step("Back to my own game", {
    goal: "Change the game's rules; and return to my project.",
    expect: "The Editor says that the bundle's rules are not here; ▶ plays my own project again.",
  }, async ({ shot }) => {
    await mode(organizer, "Editor");
    await open(organizer, "game.ts");
    // The Editor has the project's files, not the bundle's, and says nothing of it.
    assert.equal(await line(organizer, "step").count(), 0);
    await shot(organizer, "the Editor, while the bundle's game is in Prepare");
    await play(organizer);
    await dot(simulated(organizer), "Red player").waitFor();
    await shot(organizer, "after ▶");
  });

  await j.step("Passed on again, by Prepare's own way", {
    goal: "Open the file that the organizer changed, in Prepare, where my own game runs.",
    expect: "It asks what I lose; then it has the changed setup.",
  }, async ({ shot, text }) => {
    friend = await j.page({ colorScheme: "dark" });
    await friend.goto(club.url);
    await friend.locator("#play:enabled").waitFor();
    await play(friend);
    await mode(friend, "Prepare");
    const game = simulated(friend);
    await inPrepare(friend, "changed.tet-bundle");
    await question(game).waitFor({ timeout: 30_000 });
    text("it asks", await question(game).innerText());
    await shot(friend, "it asks");
    await question(game).getByRole("button", { name: "Install" }).click();
    await row(game, "Night race").getByText("changed here").waitFor({ timeout: 30_000 });
    await game.locator("#bar").filter({ hasText: /(Afternoon|Night race).* is ready/ }).waitFor({ timeout: 60_000 });
    // The simulated devices are those of the game before: they have no class in this one until they are given one.
    await game.getByText(/^Waiting for a class/).waitFor();
    await shot(friend, "opened");
  });

  await j.step("A game without setups", {
    goal: "Open the file that has the game alone.",
    expect: "The game is there, and I learn that I need a setup or devices.",
  }, async ({ shot, text }) => {
    await mode(organizer, "Editor");
    const asked = answer(organizer, true);
    await inEditor(organizer, "alone.tet-bundle");
    // Today the question has "?" where the game's name belongs.
    assert.match(await asked, /^Play the game of this bundle, \?, on simulated devices, with the devices of its setup\?/);
    text("it asks", await asked);
    const game = simulated(organizer);
    await game.locator("#package-name").filter({ hasText: "my-game, revision 1" }).waitFor({ timeout: 60_000 });
    await row(game, "bundle").waitFor();
    assert.equal(await game.locator("#live-count").innerText(), "0");
    await shot(organizer, "opened");
  });

  await j.step("A game with values of its own", {
    goal: "Open a bundle whose setups give the game a value, as most games have.",
    expect: "It opens as the other did.",
  }, async ({ shot, text }) => {
    await edit("game.ts", ["defineGame({})", "defineGame({ params: { bonus: setup.number({ min: 0, max: 9 }) } })"]);
    for (const name of ["setup.ts", "setups/evening.ts"]) await edit(name, ["const player =", "setup.setParams({ bonus: 3 });\nconst player ="]);
    const { holds } = await bundled("values.tet-bundle");
    assert.equal(holds.setups[0].values, "bonus=3");
    // Today no such bundle opens on simulated devices: the app gives the value to the simulator as text (`bundleGame` in studio/src/app.ts).
    j.allowed.push(/^bonus must be a number$/);
    await mode(organizer, "Editor");
    const asked = answer(organizer, true);
    await inEditor(organizer, "values.tet-bundle");
    await asked;
    await organizer.locator("#status").filter({ hasText: "bonus must be a number" }).waitFor({ timeout: 60_000 });
    await shot(organizer, "the app's way");
    // Prepare's way takes it.
    const game = simulated(friend);
    await inPrepare(friend, "values.tet-bundle");
    await question(game).waitFor({ timeout: 30_000 });
    text("in Prepare it asks", await question(game).innerText());
    await question(game).getByRole("button", { name: "Install" }).click();
    await row(game, "Evening").waitFor({ timeout: 30_000 });
    await ready(game, "Afternoon");
    await shot(friend, "Prepare's way");
  });

  await j.step("Files that are no good", {
    goal: "Open what arrived damaged, or comes from another Tet.",
    expect: "Each way says what is wrong with the file, and leaves my game as it was.",
  }, async ({ shot, text }) => {
    const good = JSON.parse(await readFile(sent("both.tet-bundle"), "utf8"));
    const flipped = Buffer.from(good.game, "base64");
    flipped[flipped.length >> 1] ^= 0xff;
    const bad = [
      ["cut off", JSON.stringify(good).slice(0, 2000), /^This is not a Tet bundle\.$/, /This is not a Tet bundle\./],
      ["of an older Tet", JSON.stringify({ ...good, version: 1 }), /version 1, older than this Tet reads: export it again/, /version 1, older than this Tet's 2: export it again/],
      ["of a newer Tet", JSON.stringify({ ...good, version: 3 }), /version 3, newer than this Tet knows: update Tet/, /version 3, newer than this Tet's 2: update Tet/],
      ["empty", "", /^A game file is at most 64 KiB and not empty\.$/, /This is not a Tet bundle\./],
      ["too large", JSON.stringify(good) + " ".repeat(4 << 20), /too large: a bundle is at most 4 MiB/, /too large: a bundle is at most 4 MiB/],
      ["a photo", Buffer.from([0xff, 0xd8, 0xff, 0xe0, 1, 2, 3]), /^unsupported Tet package$/, /This is not a Tet bundle\./],
      ["of two games", JSON.stringify({ ...good, setups: [{ ...good.setups[0], game: "chess" }] }), /^The setup Afternoon of the bundle is not for its game, my-game\.$/, null],
      ["with a broken game", JSON.stringify({ ...good, game: flipped.toString("base64") }), null, null],
    ];
    const game = simulated(friend), notice = game.locator("#notice"), status = organizer.locator("#status");
    const shown = ["cut off", "of a newer Tet", "a photo"], said = [];
    for (const [name, data, prepareSays, editorSays] of bad) {
      const at = `${name.replaceAll(" ", "-")}.tet-bundle`;
      await writeFile(sent(at), data);
      if (prepareSays) {
        await inPrepare(friend, at);
        await notice.filter({ hasText: prepareSays }).waitFor();
        said.push(`${name}, in Prepare: ${await notice.innerText()}`);
        if (shown.includes(name)) await shot(friend, `${name}, in Prepare`);
      }
      if (editorSays) {
        await inEditor(organizer, at);
        await status.filter({ hasText: editorSays }).waitFor();
        said.push(`${name}, in the Editor: ${await status.innerText()}`);
        if (name === "of a newer Tet") await shot(organizer, `${name}, in the Editor`);
      }
    }
    // A byte of the game is wrong. Nothing checks it before the question; then Prepare names another reason, and the app an inner one.
    await inPrepare(friend, "with-a-broken-game.tet-bundle");
    await question(game).waitFor({ timeout: 30_000 });
    await question(game).getByRole("button", { name: "Install" }).click();
    await notice.filter({ hasText: "The root plays another build of my-game: revision 1 of the bundle is not the newest there." }).waitFor({ timeout: 30_000 });
    said.push(`with a broken game, in Prepare, after Install: ${await notice.innerText()}`);
    await shot(friend, "a broken game, in Prepare");
    j.allowed.push(/SyntaxError/);
    let asked = answer(organizer, true);
    await inEditor(organizer, "with-a-broken-game.tet-bundle");
    await asked;
    await status.filter({ hasText: "SyntaxError" }).waitFor({ timeout: 60_000 });
    said.push(`with a broken game, in the Editor, after OK: ${await status.innerText()}`);
    await shot(organizer, "a broken game, in the Editor");
    // Refused, its game runs all the same in place of the project's.
    asked = answer(organizer, true);
    await inEditor(organizer, "of-two-games.tet-bundle");
    said.push(`of two games, in the Editor, asks: ${await asked}`);
    await simulated(organizer).locator("#notice").filter({ hasText: "is not for its game, my-game." }).waitFor({ timeout: 60_000 });
    assert.match(await simulated(organizer).locator("#bar").innerText(), /Afternoon is running/);
    await shot(organizer, "of two games, opened in the Editor");
    text("what each says", said.join("\n"));
  });

  await j.step("Without the Editor, and without a board", {
    goal: "Open it on the organizer's own page, from tet root, on my phone and on the laptop.",
    expect: "It says that a root is needed, and keeps the file's place.",
  }, async ({ shot, text }) => {
    j.allowed.push(/503 \(Service Unavailable\).*\/api\/root$/);
    await organizer.close();
    await friend.close();
    await club.stop();
    const root = await j.serve("root", "club", "--listen", "0");
    text("tet root club --listen 0", root.output());
    const page = await j.page({ viewport: { width: 390, height: 844 } });
    await page.goto(root.url);
    await page.locator("#bar-game").getByText("Not connected").waitFor();
    await shot(page, "on a phone, as it opens");
    const way = fromFile(page);
    if (!(await way.isVisible())) await page.locator("#toggle-panel").click();
    await way.waitFor();
    await shot(page, "on a phone, the panel with the way to open a file");
    await choose(page, () => way.click(), "both.tet-bundle");
    await page.locator("#notice").filter({ hasText: "Connect the root, then open the bundle again." }).waitFor({ timeout: 30_000 });
    await shot(page, "on a phone, the bundle chosen");
    const wide = await j.page();
    await wide.goto(root.url);
    await wide.getByText("No device at the USB answers. Connect one.").waitFor();
    await choose(wide, () => fromFile(wide).click(), "both.tet-bundle");
    await wide.locator("#notice").filter({ hasText: "Connect the root, then open the bundle again." }).waitFor({ timeout: 30_000 });
    await shot(wide, "on a laptop");
    await root.stop();
  });
});
