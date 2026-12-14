// Plays the card games as Studio does, without its page: simulated players carry cards and hold them to stations
// (docs/cards.md#in-the-simulator). node card_tests.mjs <tet_simulator.js> <built card-trucks> <built routing-game>
import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import ts from "../ts/node_modules/typescript/lib/typescript.js";
import { SimulatedGame, buttonsOf } from "../studio/simulator/game.js";

const [wasm, trucks, routing] = process.argv.slice(2).map(path => resolve(path));
const module = await (await import(pathToFileURL(wasm).href)).default();

async function begin(folder, built, change = scenario => scenario) {
  const source = new URL(`../ts/games/${folder}/`, import.meta.url);
  const file = name => readFileSync(new URL(name, source), "utf8");
  const { outputText } = ts.transpileModule(file("players.ts"), { compilerOptions: { target: "es2022", module: "esnext" } });
  const players = (await import("data:text/javascript," + encodeURIComponent(outputText))).default;
  const buttons = buttonsOf(Object.fromEntries(readdirSync(source).filter(name => name.endsWith(".ts"))
    .map(name => [name, file(name)])));
  const game = new SimulatedGame(module, {
    hex: readFileSync(built + "/package.bin").toString("hex"), names: readFileSync(built + "/names.txt", "utf8"),
    name: folder, scenario: change(JSON.parse(file("scenario.json"))), players, buttons,
  });
  game.prepare();
  game.start();
  return game;
}
const of = (game, name) => game.frame.devices.find(device => device.name === name);
const card = (game, name) => game.frame.cards.find(its => its.name === name);

// Card trucks: two truckers drive between the boxes; each visit is on the card.
{
  const game = await begin("card-trucks", trucks);
  assert.deepEqual(game.frame.cards.map(its => [its.name, its.carrier]), [["Truck 1", 3], ["Truck 2", 4]]);
  assert.equal(of(game, "North").reader, true, "a box hosts trucks, so it reads cards");
  assert.equal(of(game, "Office").reader, false);
  let held = "";

  for (let i = 0; i < 600 && !held; ++i) {
    game.step();
    held = [of(game, "North"), of(game, "South")].map(box => box.shown).find(shown => / card \d+ done$/.test(shown)) ?? "";
  }

  assert.ok(held, "a box shows a truck on its reader, and that its visit is done");
  game.play(60);
  assert.equal(game.problem, "");
  const delivered = game.stateOf(card(game, "Truck 1")).delivered + game.stateOf(card(game, "Truck 2")).delivered;
  assert.ok(delivered >= 2, `the trucks delivered ${delivered}`);
  // Every visit is one transaction that counts as an inspection, also one that moves nothing.
  for (const name of ["Truck 1", "Truck 2"]) {
    const { visits, inspections } = game.stateOf(card(game, name));
    assert.ok(visits >= 1 && Number(visits) === inspections, `${name}: ${visits} visits, ${inspections} inspections`);
  }
  assert.equal(game.frame.devices.some(device => device.problem || device.error), false);

  // A trucker who walks away takes the card along: the visit ends.
  const ann = game.devices.findIndex(device => device.name === "Ann");
  game.takeOver(ann, true);
  game.move(ann, of(game, "North").x + 1, of(game, "North").y);
  game.present(ann, "Truck 1");
  assert.equal(card(game, "Truck 1").host, of(game, "North").index, "held to the station she touches");
  assert.equal(game.view().devices[ann].touching, of(game, "North").index);
  game.move(ann, 0, 0);
  game.step();
  assert.equal(card(game, "Truck 1").host, null, "she took it along");
  assert.throws(() => game.present(ann, "Truck 1"), /Ann touches no station with a card reader/);
  assert.throws(() => game.present(ann, "Truck 2"), /Ann has no card called "Truck 2"; they have Truck 1/);
  game.dispose();
}

// The routing game: drivers shuttle the blue truck from A to B and the red one from B to C, until the sink wins. The
// scenario's round of 30 s is for its scripted actions; the drivers get the round of the setup, 900 s.
{
  // The build's folder has no metadata to work out the routers' values from (scenarioValues in ts/analysis/scenario-values.ts), so
  // they are given here as the setup tool works them out from the scenario's routers and network, which goes to no device.
  const derived = { A: { router: 0, links: 2 }, B: { router: 1, links: 5 }, C: { router: 2, links: 2 } };
  const game = await begin("routing-game", routing, ({ values: { network: _, ...values }, ...scenario }) => ({ ...scenario,
    values: { ...values, round: 900 },
    devices: scenario.devices.map(device => device.identifier ? { ...device, values: { ...device.values, ...derived[device.identifier] } } : device) }));
  game.play(3);
  assert.deepEqual(["A", "B", "C"].map(name => of(game, name).shown.split(" ")[0]), ["A", "B", "C"],
    "each router has its letter from its persistent name");

  while (game.time < 300 && !of(game, "C").shown.endsWith("WON"))
    game.play(5);

  assert.equal(game.problem, "");
  assert.ok(["A", "B", "C"].every(name => of(game, name).shown.endsWith("WON")), "every router shows the win");
  assert.equal(game.stateOf(card(game, "Blue truck")).intact, 1, "no truck crashed");
  console.log(`The card games work: the routing game won after ${game.time.toFixed()} s`);
  game.dispose();
}
