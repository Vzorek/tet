import assert from "node:assert/strict";
import { readFile, readdir } from "node:fs/promises";
import { join } from "node:path";
import { command } from "../../../studio/test/menu.mjs";
import { author } from "./author.mjs";
import { journey, until } from "./journey.mjs";

/**
 * The tutorial, docs/tutorial.md, done instruction by instruction, with its own code: what it has the author paste is read from it, so
 * this plays the tutorial as it stands. Where the app does other than the tutorial says, a comment says what it does today.
 */
const tutorial = await readFile(join(import.meta.dirname, "../../../docs/tutorial.md"), "utf8");
/** The code that the tutorial gives under `heading`, in order. */
const codeUnder = (heading) => {
  const section = tutorial.split(/^## /m).find((part) => part.startsWith(heading + "\n"));
  assert.ok(section, `the tutorial has "${heading}"`);
  return [...section.matchAll(/```(?:ts|json)\n([\s\S]*?)```/g)].map((match) => match[1]);
};

await journey("first-game", "The tutorial, as it is written", async (j) => {
  const folder = join(j.base, "campfire");
  let page, me, studio;

  await j.step("Make the game", { goal: "Start the campfire game with tet init, as the tutorial's first line says.",
    expect: "A folder with a game, and what to type next." }, async ({ text }) => {
    const made = j.tet("init", "campfire");
    assert.equal(made.status, 0, made.stderr);
    const files = await readdir(folder);
    for (const name of ["game.ts", "player-generic.ts", "game-generic.ts", "scenario.json", "players.ts"])
      assert.ok(files.includes(name), `${name}, which the tutorial names`);
    text("$ tet init campfire", made.stdout);
    text("$ ls campfire", files.sort().join("\n"));
  });

  await j.step("Start Studio", { goal: "Open the game in the browser and find where it is written.",
    expect: "The app in Prepare, with the pen at the top right to press." }, async ({ shot, text }) => {
    studio = await j.serve("studio", "campfire");
    page = await j.page();
    me = author(page, folder);
    await page.goto(studio.url);
    await page.getByText("No simulated devices yet").waitFor();
    assert.equal(await page.getByRole("radio", { name: "Prepare" }).getAttribute("aria-checked"), "true");
    text("$ tet studio campfire", studio.output());
    await shot(page, "The app opens in Prepare");
    await me.mode("Editor");
    await me.file("game.ts").waitFor();
    await page.locator("#editor .view-line").first().waitFor();
    for (const name of ["game.ts", "player-generic.ts", "game-generic.ts", "scenario.json", "players.ts"])
      assert.ok(await me.file(name).isVisible(), `${name} on the left`);
    await shot(page, "The pen, Editor");
  });

  await j.step("Look around", { goal: "See the small game that a new project holds play.",
    expect: "After some seconds it plays; a dot pressed shows its state; 1× makes time go faster; the pen goes back." }, async ({ shot, text }) => {
    await page.getByRole("button", { name: "Build and run", exact: true }).click();
    await page.locator("#build-state").getByText("Building…").waitFor();
    await shot(page, "It builds");
    await me.game.locator("#bar.running").waitFor({ timeout: 120_000 });
    assert.equal(await page.getByRole("radio", { name: "Play" }).getAttribute("aria-checked"), "true");
    await me.reaches(3);
    await shot(page, "It plays");
    await me.press("Red player");
    await until(async () => "discoveries" in (await me.state("Red player")), "its state");
    await shot(page, "A dot pressed");
    await me.speed("2×");
    const before = await me.time();
    await me.reaches(before + 4);
    await shot(page, "Faster");
    await me.mode("Editor");
    await me.file("game.ts").waitFor();
    // Built and played by ▶, the Editor lists nothing; the hammer says what there is to say of the untouched example.
    assert.equal(await me.problems.getByRole("button").count(), 0);
    assert.equal(await me.build(), "Built");
    await page.locator("#build-problems").scrollIntoViewIfNeeded();
    await shot(page, "The example built with the hammer");
    text("What the build says of the untouched example", `${await me.status.innerText()}\n\n${await me.problems.innerText()}`);
  });

  await j.step("The rules", { goal: "Replace game.ts with the tutorial's fire and players.",
    expect: "The new rules in the editor, saved to the folder, with nothing underlined." }, async ({ shot }) => {
    await me.replace("game.ts", codeUnder("The rules")[0]);
    await page.getByText("Saved to disk.", { exact: true }).waitFor();
    await shot(page, "game.ts replaced");
  });

  await j.step("Screens and buttons", { goal: "Give the player and the fire their screens, and build.",
    expect: "The build passes, or says under the code what is wrong." }, async ({ shot, text }) => {
    const [player, fire] = codeUnder("Screens and buttons");
    await me.replace("player-generic.ts", player);
    await me.newFile("fire-generic.ts", fire);
    await shot(page, "The new file");
    assert.equal(await me.build(), "Built");
    await shot(page, "Built");
    // Today the tutorial's own game gets a warning that the tutorial does not mention: the setup.ts that tet init made
    // gives no device the class fire. It stands under the package's sizes, out of sight until one scrolls.
    const warning = me.problems.getByRole("button").first();
    assert.match(await warning.innerText(), /GAME1030\s+No setup links a device to class "fire"/);
    await warning.scrollIntoViewIfNeeded();
    await shot(page, "What the build says, scrolled to");
    const built = j.tet("build", "campfire");
    assert.equal(built.status, 0, built.stderr);
    assert.deepEqual(JSON.parse(built.stdout).diagnostics.map((one) => one.code), ["GAME1030"]);
    text("$ tet build campfire", built.stdout);
    await warning.click();
    await page.locator("#file-name").getByText("game.ts", { exact: true }).waitFor();
    await shot(page, "The warning pressed");
  });

  await j.step("Who plays", { goal: "Put a fire and two woodcutters on the map.",
    expect: "Both files saved, nothing underlined." }, async ({ shot }) => {
    const [scenario, players] = codeUnder("Who plays");
    await me.replace("scenario.json", scenario);
    await shot(page, "scenario.json");
    await me.replace("players.ts", players);
    await shot(page, "players.ts");
  });

  await j.step("Play", { goal: "Watch the fire at ten times the speed.", expect: "Press the fire's dot: it goes out, after about a minute." },
    async ({ shot }) => {
      await me.play();
      await me.speed("10×");
      await me.dot("Fire").click();
      await me.box("Fire").waitFor();
      await shot(page, "The fire's dot pressed");
      await until(async () => (await me.state("Fire")).heat === 0, "the fire to go out");
      const out = await me.time();
      assert.ok(out >= 45 && out <= 120, `it went out after ${out} s, about a minute`);
      await shot(page, "The fire is out");
    });

  await j.step("Help them: warmth", { goal: "Make a piece of wood worth more while the game runs.",
    expect: "Under Game values, warmth at 30; from then on the fire lasts." }, async ({ shot }) => {
    const open = me.game.locator("#toggle-panel");
    if (!(await me.game.locator("#params").isVisible())) await open.click();
    await me.game.getByRole("heading", { name: "Game values" }).waitFor();
    await shot(page, "The panel on the right");
    const warmth = me.game.getByLabel("warmth");
    await warmth.fill("30");
    await warmth.press("Enter");
    await until(async () => (await me.state("Fire")).heat > 20, "the fire to burn again");
    await shot(page, "warmth is 30");
    const from = await me.time();
    const seen = [];
    await until(async () => { seen.push((await me.state("Fire")).heat); return (await me.time()) > from + 180; }, "three minutes more", 60_000);
    assert.ok(Math.min(...seen) > 0, `the fire lasts: ${seen}`);
    await shot(page, "Three minutes later");
  });

  await j.step("Help them: be Ann", { goal: "Take Ann over, walk her, chop, and let her go on alone.",
    expect: "The hand makes her stand; pulled, she walks; her button chops; the hand again and she goes on." }, async ({ shot }) => {
    await me.speed("1×");
    await me.press("Ann");
    const box = me.box("Ann");
    // Five pieces are the most: with fewer, a chop shows.
    await until(async () => (await me.state("Ann")).wood < 5, "Ann with fewer than five pieces", 120_000);
    await shot(page, "Ann's box");
    await box.getByRole("button", { name: "Take this player over" }).click();
    await me.game.locator(".dot.taken").waitFor();
    await shot(page, "She is yours");
    const at = () => me.at("Ann");
    // Her box opens where she stands: moved aside by its title, as it may lie over her dot.
    const title = await box.locator("header strong").boundingBox();
    await page.mouse.move(title.x + 4, title.y + 4);
    await page.mouse.down();
    await page.mouse.move(1000, 160, { steps: 5 });
    await page.mouse.up();
    const from = await at(), to = { x: 420, y: 700 };
    await page.mouse.move(from.x, from.y);
    await page.mouse.down();
    await page.mouse.move(to.x, to.y, { steps: 10 });
    await page.mouse.up();
    await until(async () => { const now = await at(); return Math.hypot(now.x - to.x, now.y - to.y) < 15; }, "Ann where she was pulled");
    const { wood } = await me.state("Ann");
    // Today a press is refused without a word while she still counts as near the fire, for some seconds after she left it.
    // An author presses again.
    let presses = 0;
    await until(async () => {
      if ((await me.state("Ann")).wood > wood) return true;
      await box.getByRole("button", { name: "chop" }).click();
      ++presses;
      const second = await me.time();
      await me.reaches(second + 2);
    }, "a piece of wood more");
    await shot(page, `Pulled away from the fire, and chopped, at press ${presses}`);
    await box.getByRole("button", { name: "Let the player play again" }).click();
    await until(async () => { const now = await at(); return Math.hypot(now.x - to.x, now.y - to.y) > 15; }, "Ann goes on alone");
  });

  await j.step("Help them: change the game", { goal: "Let them chop five times, give five pieces at once, and make warmth 25.",
    expect: "Build and run plays the changed game, and the fire lasts longer." }, async ({ shot }) => {
    await me.mode("Editor");
    await me.change("players.ts", `if (place !== "fire") player.press("chop");`,
      `if (place !== "fire") for (let i = 0; i < 5; ++i) player.press("chop");`);
    await me.change("game.ts", "player.state.local.wood.atLeast(1), player.state.local.wood.subtract(1)",
      "player.state.local.wood.atLeast(5), player.state.local.wood.subtract(5)");
    await me.change("game.ts", "max: 100 }, 5)", "max: 100 }, 25)");
    await shot(page, "The rule changed");
    await page.keyboard.press("F5");
    await page.locator("#build-state").getByText("Building…").waitFor();
    assert.equal(await me.ended(), "Built");
    await me.game.locator("#bar.running").waitFor();
    await me.speed("10×");
    await me.press("Ann");
    await until(async () => (await me.state("Ann")).wood === 5, "Ann with five pieces");
    await until(async () => (await me.state("Ann")).wood === 0, "Ann gave five at once");
    await me.press("Fire");
    await me.reaches(120);
    const { heat } = await me.state("Fire");
    await shot(page, `Two minutes on: heat ${heat}`);
  });

  await j.step("Another player, who comes late", { goal: "Use joinsAt of scenario.json and strategy of players.ts, as More about the simulator says.",
    expect: "Cid is there only after 20 seconds, and goes by his own weights." }, async ({ shot }) => {
    await me.mode("Editor");
    await me.change("scenario.json", `"player": "woodcutter", "x": 50, "y": 50 }`,
      `"player": "woodcutter", "x": 50, "y": 50 },\n    { "name": "Cid", "className": "player", "player": "lazy", "x": 70, "y": 50, "joinsAt": 20 }`);
    await me.change("players.ts", "\n} satisfies Players;", `
  lazy: {
    objectives: { west: forest(20, 20), east: forest(60, 40), fire: { position: "Fire", dwellSeconds: { min: 1, max: 3 } } },
    speed: { min: 1, max: 2 },
    strategy: (player, place) => ({ fire: 1, east: 3 }),
    onObjectiveReached(player, place) {
      if (place !== "fire") player.press("chop");
    },
  },
} satisfies Players;`);
    await me.play();
    assert.equal(await me.dot("Cid").count(), 0, "Cid is not there yet");
    await shot(page, "Before he comes");
    await me.speed("5×");
    await me.dot("Cid").waitFor({ timeout: 30_000 });
    assert.ok((await me.time()) >= 20);
    await page.emulateMedia({ colorScheme: "dark" });
    await shot(page, "Cid came, in dark colours");
    await page.emulateMedia({ colorScheme: "light" });
    await page.setViewportSize({ width: 390, height: 844 });
    await shot(page, "On a phone");
    await page.setViewportSize({ width: 1440, height: 900 });
  });

  await j.step("Take the game out", { goal: "Export the package and its setups, as On real devices says.",
    expect: "campfire.tet and a setup for each, for this game." }, async ({ shot, text }) => {
    await me.mode("Editor");
    assert.equal(await me.build(), "Built");
    const downloads = [];
    page.on("download", (download) => downloads.push(download));
    await command(page, "File", "Export package");
    await until(() => downloads.length === 2, "the package and its setup");
    const names = downloads.map((one) => one.suggestedFilename()).sort();
    assert.deepEqual(names, ["campfire-setup-1.json", "campfire.tet"]);
    const setup = await readFile(await downloads.find((one) => one.suggestedFilename().endsWith(".json")).path(), "utf8");
    // Today it is still the setup of the game that tet init made: the tutorial never has the author change setup.ts.
    assert.match(setup, /Discovery trail/);
    text("campfire-setup-1.json", setup);
    await shot(page, "After the export");
  });

  await j.step("Test it in the terminal", { goal: "See what tet test says of the finished tutorial game.",
    expect: "The game as it ended, and what is wrong with it, if anything." }, async ({ text }) => {
    const tested = j.tet("test", "campfire");
    text("$ tet test campfire", tested.stdout + tested.stderr);
    // Today it fails: expectations.json, which tet init made, is for its own example, and the tutorial does not say so.
    assert.equal(tested.status, 1);
    assert.match(JSON.parse(tested.stdout).error, /expectations\.json/);
    text("$ tet studio campfire, all it printed", studio.output());
    await page.context().close();
    await studio.stop();
  });
});
