// Plays Studio's GhostBuster example (docs/tutorial.md) without its page:
// node example_tests.mjs <tet_simulator.js> <folder of the built game>
import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import ts from "../ts/node_modules/typescript/lib/typescript.js";
import { SimulatedGame, buttonsOf } from "../studio/simulator/game.js";

const [wasm, built] = process.argv.slice(2).map(path => resolve(path));
const example = name => readFileSync(new URL("../studio/examples/ghostbuster/" + name, import.meta.url), "utf8");
const module = await (await import(pathToFileURL(wasm).href)).default();
const { outputText } = ts.transpileModule(example("players.ts"), { compilerOptions: { target: "es2022", module: "esnext" } });
const players = (await import("data:text/javascript," + encodeURIComponent(outputText))).default;

const adapters = new URL("../ts/games/ghostbuster/", import.meta.url);
const buttons = buttonsOf(Object.fromEntries(readdirSync(adapters).map(name => [name, readFileSync(new URL(name, adapters), "utf8")])));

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

  const { shared } = JSON.parse(game.ask("op=shared").body);
  // `share` lists the values of the game, unlocked and won (docs/console.md); the counts of devices are not among them.
  assert.deepEqual([shared.values, shared.conflicts], [[0, 0], []], "its shared values, and nothing to decide");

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
  assert.throws(() => hands.hold("trigger"), /no button "trigger" to hold; a pack has button/);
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

let unlocked = 0;

while (game.time < 1200 && of(game, "Base").shown !== "won") {
  game.play(5);

  if (!unlocked && of(game, "Base").shown === "unlocked")
    unlocked = game.time;
}

assert.equal(game.problem, "");
assert.ok(unlocked, "the players charge the artefacts, and the portals unlock");
assert.equal(of(game, "Base").shown, "won");
assert.ok(["North", "South"].every(name => of(game, name).shown.startsWith("closed")));
assert.equal(game.frame.devices.some(device => device.problem || device.error), false);

// The organizer changes a number while it runs: a stronger beam closes the portals sooner.
// A decision names what it depends on: the root, its session and whether it runs.
const quick = begin(), { observed: { mac, session, running } } = JSON.parse(quick.ask("op=status").body);
const changed = quick.ask(new URLSearchParams({ op: "param", mac, session, running, name: "portal.attack", value: 5 }).toString());
assert.equal(changed.status, 200, changed.body);

while (quick.time < 1200 && of(quick, "Base").shown !== "won")
  quick.play(5);

assert.ok(quick.time < game.time - 60, `${quick.time} s with portal.attack 5`);

// One alone cannot outpace an artefact's fade.
const scenario = JSON.parse(example("scenario.json"));

for (const device of scenario.devices)
  if (device.className === "pack" && device.name !== "Ann")
    delete device.player;

const alone = begin(7, scenario);
alone.play(600);
assert.ok(["Crown", "Idol", "Mask"].every(name => Number(/charge=(\d+)/.exec(of(alone, name).shown)[1]) < 1000), "one alone charges nothing");

console.log(`The example works: unlocked after ${unlocked.toFixed()} s, won after ${game.time.toFixed()} s; with portal.attack 5 after ${quick.time.toFixed()} s`);
