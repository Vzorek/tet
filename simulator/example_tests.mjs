// Plays Studio's GhostBuster example (docs/tutorial.md), on semaphores, without its page:
// node example_tests.mjs <tet_simulator.js> <folder of the built game>
import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import ts from "../ts/node_modules/typescript/lib/typescript.js";
import { SimulatedGame, buttonsOf } from "../studio/simulator/game.js";

const [wasm, built] = process.argv.slice(2).map(path => resolve(path));
const example = name => readFileSync(new URL("../ts/games/ghostbuster/" + name, import.meta.url), "utf8");
const module = await (await import(pathToFileURL(wasm).href)).default();
const { outputText } = ts.transpileModule(example("players.ts"), { compilerOptions: { target: "es2022", module: "esnext" } });
const players = (await import("data:text/javascript," + encodeURIComponent(outputText))).default;

const adapters = new URL("../ts/games/ghostbuster/", import.meta.url);
const buttons = buttonsOf(Object.fromEntries(readdirSync(adapters).filter(name => name.endsWith(".ts"))
  .map(name => [name, readFileSync(new URL(name, adapters), "utf8")])));

function begin(seed = 7, scenario = JSON.parse(example("scenario.json"))) {
  const game = new SimulatedGame(module, {
    hex: readFileSync(built + "/package.bin").toString("hex"), names: readFileSync(built + "/names.txt", "utf8"),
    name: "GhostBuster", scenario: { ...scenario, seed }, players, buttons,
  });
  game.prepare();
  game.start();
  return game;
}
const of = (game, name) => game.frame.devices.find(device => device.name === name);

// The same seed plays the same game, and another one another.
const after = (seed, seconds) => { const game = begin(seed); game.play(seconds); const out = JSON.stringify(game.view()); game.dispose(); return out; };
assert.equal(after(7, 60), after(7, 60));
assert.notEqual(after(7, 60), after(8, 60));

// Its scenario makes a game for a trace too.
{
  const engine = new module.TetSimulator(readFileSync(built + "/package.bin").toString("hex"), example("scenario.json"));
  assert.ok(JSON.parse(engine.readFrame()).devices.length > 5);
  engine.delete();
}

// Neither do stopping time, going on by steps, and what the page asks meanwhile change it.
{
  const game = begin(), running = () => JSON.parse(game.ask("op=status").body).observed.running;
  game.play(20);
  game.ask("op=pause");
  assert.equal(running(), "0", "the page sees it stand");

  for (let i = 0; i < 20; ++i) {
    game.play(1);

    // A refusal is an answer too; what this console fails at would block all that comes after it.
    for (const op of ["live&since=0", "devices", "params", "shared", "labels", "status"])
      assert.ok([200, 409].includes(game.ask("op=" + op).status), op);
  }

  // The game has no values of the game, so a partial root has nothing to share or decide (docs/console.md).
  const shared = game.ask("op=shared");
  if (shared.status === 200) assert.deepEqual(JSON.parse(shared.body).shared?.values ?? [], [], "no values of the game");

  game.ask("op=start");
  assert.equal(running(), "1");
  game.play(20);
  assert.equal(JSON.stringify(game.view()), after(7, 60));
  game.dispose();
}

// What a player cannot do is said in words.
{
  const game = begin(), { hands } = game.person(game.devices.findIndex(device => device.name === "Ann"));
  assert.throws(() => hands.state.chrage, /a pack has no "chrage"; it has .*charge/);
  assert.throws(() => hands.hold("trigger"), /no button "trigger" to hold; a pack has sw1, sw2/);
  game.dispose();
}

// A reading nobody set reads 0, as a released button does on a board: a pack fires while SW2 alone is held, though
// nothing ever set SW1, and stops when it is let go.
{
  const game = begin(), ann = game.frame.devices.indexOf(of(game, "Ann"));
  const firing = () => JSON.parse(of(game, "Ann").shown).includes("#4b6432");
  game.takeOver(ann, true);
  game.move(ann, 14, 22);
  game.play(5);
  game.hold(ann, "sw2", true);
  game.play(3);
  assert.ok(firing(), "SW2 alone fires the beam");
  game.hold(ann, "sw2", false);
  game.play(3);
  assert.ok(!firing(), "the beam stops once SW2 is let go");
  assert.equal(of(game, "Ann").error, null, of(game, "Ann").problem);
  game.dispose();
}

const game = begin();
assert.equal(of(game, "Petr").on, false, "Petr comes late");
game.play(50);
const { x, y } = of(game, "Ann");
game.takeOver(game.frame.devices.indexOf(of(game, "Ann")), true);
game.play(10);
assert.deepEqual([of(game, "Ann").x, of(game, "Ann").y], [x, y], "somebody taken over stands still");
game.takeOver(game.frame.devices.indexOf(of(game, "Ann")), false);
game.play(10);
assert.ok(of(game, "Petr").on, "Petr came");

// One who goes home is switched off at their leavesAt, as tet test does it: seconds after the start.
{
  const scenario = JSON.parse(example("scenario.json"));
  scenario.devices.find(device => device.name === "Ann").leavesAt = 30;
  const leaving = begin(7, scenario);
  leaving.play(29);
  assert.ok(of(leaving, "Ann").on, "Ann plays");
  leaving.play(2);
  assert.equal(of(leaving, "Ann").on, false, "Ann went home");
  leaving.dispose();
}

// The players win when every artefact is green at the same time, which the organizer judges by eye: the game keeps
// no win, and the root shows nothing of it.
const artefacts = ["Crown", "Idol", "Mask"];
// An artefact's LEDs are a bar of its charge, green from the goal on.
const lit = (g, name) => JSON.parse(of(g, name).shown).filter(led => led !== "#000000");
const allGreen = g => artefacts.every(name => lit(g, name).includes("#00ff00"));

while (game.time < 1200 && !allGreen(game))
  game.play(1);

assert.equal(game.problem, "");
assert.ok(allGreen(game), "the players charge every artefact at once");
assert.equal(game.frame.devices.some(device => device.problem || device.error), false);
assert.ok(!game.frame.devices.some(device => device.className === "portal"), "there are no portals");

// The organizer changes a number while it runs: with a lower goal, the artefacts are green sooner.
// A decision names what it depends on: the root, its session and whether it runs.
const quick = begin(), { observed: { mac, session, running } } = JSON.parse(quick.ask("op=status").body);
const changed = quick.ask(new URLSearchParams({ op: "param", mac, session, running, name: "artefact.goal", value: 50 }).toString());
assert.equal(changed.status, 200, changed.body);

while (quick.time < 1200 && !allGreen(quick))
  quick.play(1);

assert.ok(allGreen(quick) && quick.time < game.time, `${quick.time} s with artefact.goal 50`);

// One alone cannot outpace an artefact's fade.
const scenario = JSON.parse(example("scenario.json"));

for (const device of scenario.devices)
  if (device.className === "pack" && device.name !== "Ann")
    delete device.player;

const alone = begin(7, scenario);
alone.play(600);
// Under 1000 of 10,000, at most 2 of the 12 LEDs.
assert.ok(artefacts.every(name => lit(alone, name).length <= 2), "one alone charges nothing");

console.log(`The example works: every artefact green at once after ${game.time.toFixed()} s; with artefact.goal 50 after ${quick.time.toFixed()} s`);
