import assert from "node:assert/strict";
import { readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { author } from "./author.mjs";
import { journey, until } from "./journey.mjs";

/**
 * The mistakes that authors make, each made in the Editor, read, followed to its place, compared with what `tet build` and `tet test`
 * print, mended, and played again. The game is the tutorial's campfire with a setup of its own, so that it starts without a warning.
 */
const docs = join(import.meta.dirname, "../../../docs");
const errors = await readFile(join(docs, "errors.md"), "utf8");
const fenced = /```(?:ts|json)\n([\s\S]*?)```/g;
const codeOf = async () => {
  const blocks = [...(await readFile(join(docs, "tutorial.md"), "utf8")).matchAll(fenced)].map((match) => match[1]);
  const [game, player, fire, scenario, players] = blocks;
  return { "game.ts": game.replace("}, 5) }", "}, 30) }"), "player-generic.ts": player, "fire-generic.ts": fire, "scenario.json": scenario, "players.ts": players,
    "setup.ts": `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Campfire" });

setup.materialize(rules.fire).linkByName("Fire");
setup.materialize(rules.player).linkManually();

export default setup;
` };
};

await journey("mistakes", "The mistakes that authors make", async (j) => {
  const folder = join(j.base, "campfire");
  let page, me;

  /** What the terminal says of the game as it is now: its result, with each message as the app's rows have it, `file:line:column`, code and words. */
  const terminal = (command, text, ...args) => {
    const ran = j.tet(command, "campfire", ...args);
    text(`$ ${["tet", command, "campfire", ...args].join(" ")} (ends with ${ran.status})`, (ran.stdout + ran.stderr).replace(/,?\s*"sizes": \{[\s\S]*?\n  \}/, ""));
    const { error, diagnostics = [], ...rest } = JSON.parse(ran.stdout);
    return { ...rest, status: ran.status, error, rows: diagnostics.map((one) => `${one.file.slice(1)}:${one.line}:${one.column} · ${one.code}\n${one.message}`) };
  };
  const rows = () => me.problems.locator("button:not(.related)");
  /** The app's rows as `terminal` gives them. */
  const listed = async () => (await rows().allInnerTexts()).map((row) => row.replace(/^[A-Z]+ · /, ""));
  const matches = (found, says) => {
    assert.equal(found.length, says.length, found.join("\n"));
    for (const [i, [place, code, words]] of says.entries()) {
      assert.ok(found[i].startsWith(`${place}:`), `${found[i]} is at ${place}`);
      if (code) assert.ok(found[i].split("\n")[0].endsWith(` · ${code}`), found[i]);
      assert.match(found[i], words);
    }
  };
  /** Presses each problem: the editor goes to its line. The link beside one with a code of Tet's leads to its section of errors.md. */
  const follow = async (says, shot, text) => {
    for (const [i, [place, code]] of says.entries()) {
      const row = rows().nth(i), [file, line] = place.split(":");
      await row.click();
      await page.locator("#file-name").getByText(file, { exact: true }).waitFor();
      await page.locator("#editor .active-line-number").getByText(line, { exact: true }).waitFor();
      await shot(page, `Problem ${i + 1} pressed`);
      const link = row.locator("xpath=..").locator("a");
      if (!code?.startsWith("GAME")) { assert.equal(await link.count(), 0); continue; }
      const href = await link.getAttribute("href");
      assert.ok(href.endsWith(`docs/errors.md#${code.toLowerCase()}`), href);
      assert.ok(errors.includes(`\n### ${code}\n`), `${code} in errors.md`);
      text(`Its ? leads to ${href}`, errors.split(`\n### ${code}\n`)[1].split("\n### ")[0].trim());
    }
  };

  /**
   * One mistake, made in `edits` (`[file, from, to]`), and mended at the end.
   * - `says`: the problems that ▶ lists, in order, each `[file:line, code, words]`; with `plays`, the game plays all the same;
   * - `builds`: those that the hammer lists, where they are others;
   * - `tests`: what `tet test` gives as its failures, where `tet build` has none;
   * - `underlined`: the editor says it before any build;
   * - `stale`: the bar goes on saying "Build failed" though it is mended and plays, until the next build;
   * - `meanwhile`: what else the author looks at before mending it.
   */
  const mistake = (title, { goal, expect, edits, says, plays = false, builds = says, tests, underlined = false, stale = false, meanwhile }) =>
    j.step(title, { goal, expect }, async ({ shot, text }) => {
      const right = {};
      for (const [file, from, to] of edits) {
        right[file] ??= await me.onDisk(file);
        await me.change(file, from, to);
      }
      if (underlined) await page.locator("#editor .squiggly-error").first().waitFor();
      await shot(page, underlined ? "Underlined as it is written" : "As it is written");

      if (plays) {
        await me.play();
        await me.reaches(3);
        await shot(page, "▶ plays it");
        await me.mode("Editor");
      } else {
        await page.getByRole("button", { name: "Build and run", exact: true }).click();
        await page.locator("#build-state").getByText("Build failed").waitFor({ timeout: 120_000 });
      }
      await shot(page, "What the Editor says after ▶");
      matches(await listed(), says);
      await follow(says, shot, text);

      if (builds !== says) {
        assert.equal(await me.build(), "Built");
        matches(await listed(), builds);
        await shot(page, "What it says after the hammer");
        await follow(builds, shot, text);
      }
      const built = terminal("build", text);
      if (tests) {
        assert.deepEqual([built.status, built.rows], [0, []]);
        const tested = terminal("test", text);
        assert.equal(tested.status, 1);
        assert.match(JSON.stringify(tested.failures), tests);
      } else assert.deepEqual(built.rows, await listed(), "the terminal says the same");
      await meanwhile?.({ shot, text });

      for (const [file, was] of Object.entries(right)) await me.replace(file, was);
      await me.play();
      if (stale) {
        await page.locator("#build-state").getByText("Build failed").waitFor();
        await shot(page, "Mended, and it plays");
      }
      await me.mode("Editor");
      assert.equal(await me.problems.locator("button").count(), 0, "no problem is left");
      if (stale) assert.equal(await me.build(), "Built");
      assert.doesNotMatch(await page.locator("#build-state").innerText(), /failed/);
    });

  await j.step("The game before the mistakes", { goal: "Have the campfire play without an error or a warning.",
    expect: "It builds clean, in the terminal and in the app, and plays." }, async ({ shot, text }) => {
    assert.equal(j.tet("init", "campfire").status, 0);
    for (const [name, code] of Object.entries(await codeOf())) await writeFile(join(folder, name), code);
    await rm(join(folder, "expectations.json"));
    assert.deepEqual(terminal("build", text).rows, []);
    const studio = await j.serve("studio", "campfire");
    page = await j.page();
    me = author(page, folder);
    await page.goto(studio.url);
    await me.mode("Editor");
    await me.file("game.ts").waitFor();
    await me.play();
    await shot(page, "It plays");
    await me.mode("Editor");
  });

  await mistake("A bracket is missing", { goal: "Write a rule, and forget the last bracket.",
    expect: "It is underlined at once; ▶ refuses it, with its line; the game played before goes on in Play.", underlined: true,
    edits: [["game.ts", "heat.subtract(1));", "heat.subtract(1);"]], says: [["game.ts:9", "TS1005", /'\)' expected/]],
    meanwhile: async ({ shot }) => {
      await me.mode("Play");
      await me.game.locator("#bar.running").waitFor();
      await page.locator("#build-state").getByText("Build failed").waitFor();
      await shot(page, "Meanwhile in Play: the game before the mistake");
      await page.locator("#build-state").getByRole("button", { name: "Problems" }).click();
      await page.locator("#build-problems").waitFor();
      await shot(page, "Problems, pressed in the bar");
    } });

  await mistake("A field is misspelled", { goal: "Give the player wood, and write wod.", expect: "The line, and the field that was meant.", underlined: true,
    edits: [["game.ts", "player.state.local.wood.add(1)", "player.state.local.wod.add(1)"]], says: [["game.ts:15", "TS2551", /Did you mean 'wood'/]] });

  await mistake("A method is misspelled", { goal: "Cool the fire, and write substract.", expect: "The line, and the method that was meant.", underlined: true,
    edits: [["game.ts", "fire.state.local.heat.subtract(1)", "fire.state.local.heat.substract(1)"]], says: [["game.ts:9", "TS2551", /Did you mean 'subtract'/]] });

  // Today ▶ plays it and lists nothing: what the build warned of is cleared as the game starts. Only the hammer shows it.
  await mistake("A rule can never run", { goal: "Let the player give wood with at least 6 pieces, where 5 are the most.",
    expect: "The game plays, with a warning that the rule never runs.", plays: true,
    edits: [["game.ts", "wood.atLeast(1)", "wood.atLeast(6)"]], says: [], builds: [["game.ts:17", "GAME1020", /never holds/]] });

  // Today ▶ lists only the mistake of players.ts; the warning that the event never happens shows after the hammer.
  await mistake("No button makes an event", { goal: "Empty the player's buttons, and forget that chop needs one.",
    expect: "That nothing fires chop any more.", edits: [["player-generic.ts", "on: { chop: () => game.events.chop() }", "on: {}"]],
    says: [["players.ts:18", "", /chop/]], builds: [["game.ts:15", "GAME1030", /chop/]] });

  await mistake("A test is used by nothing", { goal: "Write a test to use later.", expect: "That nothing uses it, and what to do.",
    edits: [["game.ts", "export default definePackage", "const rich = player.state.local.wood.atLeast(3);\n\nexport default definePackage"]],
    says: [["game.ts:21", "GAME1003", /not part of any event/]] });

  await mistake("Two mistakes in the rules", { goal: "Take wood with add(-1), and let the fire cool every 0 seconds.", expect: "Both, each at its line.",
    edits: [["game.ts", "wood.add(1)", "wood.add(-1)"], ["game.ts", "seconds(1)", "seconds(0)"]],
    says: [["game.ts:9", "GAME1003", /at least 100 ms/], ["game.ts:15", "GAME1003", /amount is -1/]] });

  // Today only the one of the rules is listed: the screens are not read until the rules are right.
  await mistake("A mistake in the rules, another in a screen", { goal: "Take wood with add(-1), and misspell the event in the player's buttons.",
    expect: "Both, each in its file.",
    edits: [["game.ts", "wood.add(1)", "wood.add(-1)"], ["player-generic.ts", "game.events.chop()", "game.events.chopp()"]],
    says: [["game.ts:15", "GAME1003", /amount is -1/]] });

  // Today "Build failed" stays in the bar once it is mended: a change of scenario.json alone needs no build, and only a build clears it.
  await mistake("A class of the scenario is misspelled", { goal: "Place a fire, and write fier.", expect: "The line, and the classes that there are.",
    edits: [["scenario.json", `"className": "fire"`, `"className": "fier"`]], says: [["scenario.json:8", "", /no class "fier"; it has fire, player, game/]], stale: true,
    // Today tet test says only that the device is unassigned, not that the class is none of the game's.
    tests: /^\[\{"device":1,"error":null,"problem":"unassigned"\}\]$/ });

  await mistake("A name of the setup is wrong", { goal: "Link the fire by a name with a space.", expect: "The line, and what a name may be.",
    edits: [["setup.ts", `linkByName("Fire")`, `linkByName("Fire 1")`]], says: [["setup.ts:6", "GAME1024", /1 to 12 letters, digits/]] });

  await mistake("A class of the setup is misspelled", { goal: "Give the setup the fire, and write fier.", expect: "The line, and the class that was meant.", underlined: true,
    edits: [["setup.ts", "rules.fire", "rules.fier"]], says: [["setup.ts:6", "TS2339", /'fier' does not exist/]] });

  await j.step("A comma is missing in scenario.json", { goal: "Place the devices, and forget a comma.",
    expect: "That scenario.json is wrong, at its line, to press and go there." }, async ({ shot, text }) => {
    const right = await me.onDisk("scenario.json");
    await me.change("scenario.json", `"near": 10,`, `"near": 10`);
    await page.locator("#editor .squiggly-error").first().waitFor();
    await me.open("game.ts");
    await page.getByRole("button", { name: "Build and run", exact: true }).click();
    // Today the message names no file, is no row to press, and the bar does not say that it failed.
    await me.status.getByText(/SyntaxError: Expected ',' .* \(line 6 column 3\)/).waitFor();
    assert.doesNotMatch(await me.status.innerText(), /scenario\.json/);
    assert.equal(await me.problems.locator("button").count(), 0);
    assert.doesNotMatch(await page.locator("#build-state").innerText(), /failed/);
    await shot(page, "What ▶ says, with another file open");
    assert.equal(terminal("build", text).status, 0);
    const tested = terminal("test", text);
    assert.equal(tested.status, 1);
    await me.replace("scenario.json", right);
    await me.play();
    await me.mode("Editor");
  });

  await j.step("A screen that fails as the game runs", { goal: "Show the fire's heat in words, and forget the fourth, for a heat over 50.",
    expect: "The simulation says that the fire stopped, and leads to the line of the screen's code." }, async ({ shot, text }) => {
    const right = await me.onDisk("fire-generic.ts");
    await me.replace("fire-generic.ts", right.replace(/  render: .*\n/, `  render(event, api) {
    const words = ["cold", "warm", "hot"];
    api.text(words[Math.ceil(game.state.local.heat.get() / 25)].toUpperCase());
  },\n`));
    assert.notEqual(await me.onDisk("fire-generic.ts"), right);
    await shot(page, "As it is written");
    await me.play();
    await me.dot("Fire").click();
    await me.box("Fire").waitFor();
    await me.speed("5×");
    // Over 50 the screen throws, and the fire stops: its heat stands still from then on.
    let heat = -1, since = 0;
    await until(async () => {
      const now = (await me.state("Fire")).heat, time = await me.time();
      if (now !== heat) { heat = now; since = time; }
      return time - since > 30;
    }, "the fire to stop", 180_000);
    assert.ok(heat > 50, `it stopped at ${heat}`);
    await me.box("Fire").getByText("Details", { exact: true }).click();
    await shot(page, `The fire stands at ${heat} for 30 seconds`);
    const shown = await me.game.locator("body").innerText();
    text("What Play says", shown);
    // Today nothing in Play says so, nor in the Editor.
    assert.doesNotMatch(shown, /needs a look|internal|fire-generic|toUpperCase/i);
    await me.mode("Editor");
    await shot(page, "Back in the Editor");
    assert.equal(await me.problems.locator("button").count(), 0);
    // tet test does not see it either, as no player plays there; --explore finds it, without its line.
    assert.equal(terminal("test", text).status, 0);
    const { findings } = terminal("test", text, "--explore", "--seeds", "1", "--minutes", "3");
    assert.deepEqual(findings.map(({ kind, device }) => [kind, device]), [["hardError", "Fire"]]);
    await me.replace("fire-generic.ts", right);
    await me.play();
    await shot(page, "Mended, it plays again");
  });
});
