import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";
import type { RuntimePackage } from "../analysis/runtime-package.js";
import { scenarioValues } from "../analysis/scenario-values.js";

// Setup files (docs/setups.md): checked against the built game, and written as the admin page's setup form takes them.
const authoring = JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)));

const game = `import { definePackage, defineGame, deviceClass, setup, number } from ${authoring};
export const game = defineGame({ params: { rounds: setup.number({ min: 1, max: 5 }) } });
const teamNames = setup.names({ min: 2, max: 3 });
export const player = deviceClass({ name: "player", params: {
  team: setup.key(teamNames), captain: setup.Flag(), level: setup.number({ min: 0, max: 2 }, { values: { low: 0, mid: 1, high: 2 } }),
}, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
player.on("go", player.state.local.n.add(1)).precondition(player.state.local.n.atMost(8));
export default definePackage({ root: "full", classes: [player] });
`;

const setupOf = (body: string) => `import { createSetup } from ${authoring};
import * as rules from "../game.js";
${body}
export default setup;
`;

type Built = { errors: string[]; files: Record<string, string> };
async function build(setups: Record<string, string>, source = game): Promise<Built> {
  const dir = await mkdtemp(join(tmpdir(), "tet-setup-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), source);
    await mkdir(join(dir, "setups"));
    for (const [name, body] of Object.entries(setups)) await writeFile(join(dir, "setups", name), setupOf(body));
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts", "setups/*.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
      .map(item => `${item.file ? item.file.fileName.replace(/^.*\//, "") + ": " : ""}${ts.flattenDiagnosticMessageText(item.messageText, "\n")}`);
    const files = Object.fromEntries(await Promise.all(result.files.filter(file => /setup-\d+\.json$/.test(file))
      .map(async file => [file.replace(/^.*\//, ""), await readFile(file, "utf8")] as const)));
    return { errors, files };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("a setup file becomes the setup form's rows, with names and labels as numbers", async () => {
  const built = await build({ "two-teams.ts": `
    const setup = createSetup(rules, { number: 4 });
    setup.setParams({ rounds: 3, teamNames: ["Foxes", "Owls"] });
    const player = setup.materialize(rules.player);
    player.linkByName("A", { team: "Owls", captain: true, level: "mid" });
    player.linkByMarker({ colour: 3, marking: 17 }, { team: 0, captain: false, level: 0 });
    player.linkByColour(4, { team: 1, captain: false, level: "high" });
    player.linkManually({ min: 0, max: 4 }, { team: 1, captain: false, level: "low" });
    player.linkByMac("02:00:00:00:00:01", { team: 0, captain: false, level: 0 });
  ` });
  assert.deepEqual(built.errors, []);
  const { game: name, ...setup } = JSON.parse(built.files["setup-4.json"]);
  assert.match(name, /^tet-setup-/);
  assert.deepEqual(setup, {
    number: 4, name: "two-teams", values: "teamNames=Foxes,Owls rounds=3",
    devices: ["name=A player team=1 captain=1 level=1", "colour=3 marking=17 player team=0 captain=0 level=0",
      "colour=4 player team=1 captain=0 level=2", "manual=0-4 player team=1 captain=0 level=0", "020000000001 player team=0 captain=0 level=0"].join("\n"),
    cards: "",
  });
});

test("the build refuses a setup that does not fit the game, where it is wrong", async () => {
  const built = await build({
    "a.ts": `
      const setup = createSetup(rules, { number: 1 });
      setup.setParams({ rounds: 9, teamNames: ["Foxes"], speed: 2 });
      const player = setup.materialize(rules.player);
      player.linkByName("A", { team: "Wolves", captain: true, level: "top" });
      player.linkByName("B");
      player.linkByName("toolongforaname", { colour: 1 } as never);
      player.linkByColour(300);
      player.linkByMarking(0, { team: 0, captain: false, level: 0 });
      player.linkByName("A");
      player.linkManually({ min: 3, max: 2 });
      player.linkManually();
    `,
    "b.ts": `
      const setup = createSetup(rules, { number: 1 });
      setup.setParams({ rounds: 1, teamNames: ["Foxes", "Owls"] });
    `,
  });
  assert.deepEqual(built.files, {});
  assert.deepEqual(built.errors.sort(), [
    "a.ts: A device's colour is from 1 to 255: colour 0 is what a device has when never given one.",
    "a.ts: A device's marking is from 1 to 65535: marking 0 is what a device has when never given one.",
    "a.ts: A device's name is 1 to 12 letters, digits, '-' or '_'.",
    "a.ts: Class player is linked by hand twice.",
    "a.ts: linkManually takes { min, max }: whole numbers up to 65535, min at most max.",
    "a.ts: Class player needs captain in its values.",
    "a.ts: Class player needs captain in its values.",
    "a.ts: Class player needs level in its values.",
    "a.ts: Class player needs level in its values.",
    "a.ts: Class player needs team in its values.",
    "a.ts: Class player needs team in its values.",
    "a.ts: The game has no setup value speed.",
    "a.ts: Two links have name=A: the second would never match.",
    "a.ts: level is a whole number from 0 to 2, or one of low, mid, high.",
    "a.ts: rounds is a whole number from 1 to 5.",
    "a.ts: team is one of the names teamNames: Foxes, or its number from 0.",
    "a.ts: teamNames has 1 names; the game takes 2 to 3.",
    "b.ts: Setup number 1 is also setups/a.ts's: each setup has its own.",
  ].sort());
});

// Cards: guest classes link by uid, colour, marking or both; device classes do not link by uid, nor guests by name.
const cardGame = `import { definePackage, deviceClass, setup, number } from ${authoring};
export const box = deviceClass({ name: "box", state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
export const truck = deviceClass({ name: "truck", guest: true, params: { load: setup.number({ min: 0, max: 5 }) },
  state: { local: { m: number({ min: 0, max: 9 }, 0) } } });
box.on("go", box.state.local.n.add(1)).precondition(box.state.local.n.atMost(8));
truck.onEnter(box, self => self.state.local.m.add(1));
export default definePackage({ root: "full", classes: [box, truck] });
`;

test("guest classes link cards, in the order of the calls", async () => {
  const built = await build({ "cards.ts": `
    const setup = createSetup(rules, { number: 2, name: "Trucks" });
    const truck = setup.materialize(rules.truck);
    truck.linkByUid("0a:0b:0c:0d:0e:0f", { load: 1 });
    truck.linkByColour(2, { load: 3 });
    truck.linkByMarker({ colour: 2, marking: 9 }, { load: 4 });
    truck.linkByMarking(9, { load: 5 });
    setup.materialize(rules.box).linkByName("A");
  ` }, cardGame);
  assert.deepEqual(built.errors, []);
  const setup = JSON.parse(built.files["setup-2.json"]);
  assert.equal(setup.devices, "name=A box");
  assert.deepEqual(setup.cards.split("\n"), ["uid=0a0b0c0d0e0f truck load=1", "colour=2 truck load=3",
    "colour=2 marking=9 truck load=4", "marking=9 truck load=5"]);
  const wrong = await build({ "cards.ts": `
    const setup = createSetup(rules, { number: 2 });
    (setup.materialize(rules.truck) as any).linkByName("A", { load: 1 });
    (setup.materialize(rules.box) as any).linkByUid("0a0b0c0d0e0f");
  ` }, cardGame);
  assert.deepEqual(wrong.errors.sort(), [
    "cards.ts: Class box is no guest class: link its devices by name, colour, marking or MAC.",
    "cards.ts: Class truck is a guest class: link its cards by uid, colour or marking.",
  ]);
  // TypeScript knows them apart too, and the values a class takes.
  const typed = await build({ "cards.ts": `
    const setup = createSetup(rules, { number: 2 });
    setup.materialize(rules.truck).linkByName("A");
    setup.materialize(rules.box).linkByUid("0a0b0c0d0e0f");
    setup.materialize(rules.truck).linkByColour(1, { load: true });
  ` }, cardGame);
  const errors = typed.errors.join("\n");
  assert.match(errors, /Property 'linkByName' does not exist on type 'MaterializedGuest/);
  assert.match(errors, /Property 'linkByUid' does not exist on type 'MaterializedDevice/);
  assert.match(errors, /Type 'true' is not assignable/);
});

test("a class that reads its identifier is linked by a name or a colour among its labels", async () => {
  const lettered = `import { definePackage, deviceClass, setup, number } from ${authoring};
export const box = deviceClass({ name: "box", state: { local: {
  letter: number({ min: 0, max: 9 }, setup.fromIdentifier("letter", { values: { A: 0, B: 1 } })), n: number({ min: 0, max: 9 }, 0),
} } });
box.on("go", box.state.local.n.add(1)).precondition(box.state.local.n.atMost(8));
export default definePackage({ root: "full", classes: [box] });
`;
  const built = await build({ "letters.ts": `
    const setup = createSetup(rules, { number: 1 });
    const box = setup.materialize(rules.box);
    box.linkByName("A");
    box.linkByMarker({ colour: 1, marking: 4 });
  ` }, lettered);
  assert.deepEqual(built.errors, []);
  assert.equal(JSON.parse(built.files["setup-1.json"]).devices, "name=A box\ncolour=1 marking=4 box");
  const wrong = await build({ "letters.ts": `
    const setup = createSetup(rules, { number: 1 });
    const box = setup.materialize(rules.box);
    box.linkByName("C");
    box.linkByMarking(4);
  ` }, lettered);
  assert.equal(wrong.errors.filter(error => /reads letter from the name or colour it is linked by/.test(error)).length, 2);
});

// A fixed network (setup.graph): its nodes a list the setup gives, its links pairs of them, which the setup tool expands
// into each node's row: the node's place, from the row's name, and a bit for each node linked to it.
const network = `import { definePackage, deviceClass, setup, number } from ${authoring};
const routers = setup.names({ min: 2, max: 32 });
const network = setup.graph(routers, { edges: { max: 3 } });
const router = setup.fromIdentifier("router", routers);
export const box = deviceClass({ name: "box", state: { local: {
  id: number({ min: 0, max: 31 }, router), links: number(network.neighbours(router)), n: number({ min: 0, max: 9 }, 0),
} } });
box.on("go", box.state.local.n.add(1)).precondition(box.state.local.n.atMost(8));
export default definePackage({ root: "full", classes: [box] });
`;

test("a setup's graph becomes each node's place and links in its row, a link both ways", async () => {
  const names = Array.from({ length: 32 }, (_, i) => `R${i}`);
  const built = await build({ "net.ts": `
    const setup = createSetup(rules, { number: 1 });
    setup.setParams({ routers: ${JSON.stringify(names)}, network: ["R0-R1", "R1-R31", "R2-R0"] });
    const box = setup.materialize(rules.box);
    for (const name of ["R0", "R1", "R31", "R5"]) box.linkByName(name);
  ` }, network);
  assert.deepEqual(built.errors, []);
  const setup = JSON.parse(built.files["setup-1.json"]);
  assert.equal(setup.values, `routers=${names.join(",")}`, "the graph is not on the devices");
  assert.deepEqual(setup.devices.split("\n"), ["name=R0 box router=0 links=6", "name=R1 box router=1 links=2147483649",
    "name=R31 box router=31 links=2", "name=R5 box router=5 links=0"]);
});

test("a scenario's devices get the values a setup tool works out, from their identifiers and the graph", () => {
  // The keys and classes of the network game above, as the build's metadata gives them.
  const game = {
    keys: [
      { key: 1, name: "routers", kind: "names", min: 2, max: 32, labels: [], source: "game" },
      { key: 2, name: "router", kind: "number", min: 0, max: 31, labels: [], derived: { from: "name", names: "routers" } },
      { key: 3, name: "links", kind: "number", min: 0, max: 4294967295, labels: [],
        derived: { graph: "network", nodes: "routers", edges: 3, node: "router" } },
    ],
    classes: [{ name: "box", root: false, requiredKeys: [2, 3] }, { name: "game", root: true, requiredKeys: [] }],
  } as unknown as RuntimePackage;
  const scenario = {
    values: { routers: ["A", "B", "C"], network: ["A-B", "B-C"] },
    devices: [{ identifier: "B", className: "box" }, { identifier: "C" }, { identifier: "Q", className: "box" },
      { className: "game" }, { identifier: "A", className: "box", values: { links: 2 } }],
  };
  const expanded = scenarioValues(game, scenario);
  assert.deepEqual(expanded.values, { routers: ["A", "B", "C"] }, "the graph goes to no device");
  assert.deepEqual(expanded.devices.map(device => device.values), [{ router: 1, links: 5 }, { router: 2, links: 2 }, undefined,
    undefined, { router: 0, links: 2 }]);
  assert.throws(() => scenarioValues(game, { ...scenario, devices: [{ identifier: "A", values: { links: 3 } }] }),
    /A's links is 2, from its identifier and the scenario's values; it gives 3/);
  assert.throws(() => scenarioValues(game, { ...scenario, values: { ...scenario.values, network: ["A-D"] } }), /A-D is not a link of network/);
  // Without the graph, the values a device gives stand; the list the scenario does not give is "1", "2", in the values.
  const bare = scenarioValues(game, { devices: [{ identifier: "1", values: { links: 7 } }] });
  assert.deepEqual(bare.devices[0].values, { links: 7, router: 0 });
  assert.deepEqual(bare.values, { routers: ["1", "2"] });
});

test("the build refuses a graph that does not fit, and a row that gives what the setup tool works out", async () => {
  const built = await build({ "net.ts": `
    const setup = createSetup(rules, { number: 1 });
    setup.setParams({ routers: ["A", "B", "C"], network: ["A-B", "B-A", "C-C", "A-D", "A+C"] });
    const box = setup.materialize(rules.box);
    box.linkByName("A", { links: 3 });
    box.linkByName("Z");
    box.linkByMac("020000000001");
  ` }, network);
  const errors = built.errors.join("\n");
  assert.match(errors, /network has 5 links; the game takes at most 3/);
  assert.match(errors, /network links B and A twice: a link works both ways/);
  assert.match(errors, /C-C links C to itself/);
  assert.match(errors, /A link of network is two names of routers with a '-' between: A, B, C/);
  assert.match(errors, /links comes from the setup's network: the link does not give it/);
  assert.match(errors, /Class box reads router from the device's name, which must be one of routers: A, B, C/);
  assert.equal(errors.match(/reads router from the device's name/g)?.length, 2, "Z, and the row matched by its MAC");
  const missing = await build({ "net.ts": `
    const setup = createSetup(rules, { number: 1 });
    setup.setParams({ routers: ["A", "B"] });
  ` }, network);
  assert.match(missing.errors.join("\n"), /The setup needs the game's network, its links as pairs of routers/);
});

test("a list of setup names holds up to 32, and a keyed value at most 16 entries", async () => {
  const names = (max: number, keyed = false) => `import { definePackage, defineGame, deviceClass, setup, keyed, Sum, number } from ${authoring};
const teams = setup.names({ min: 2, max: ${max} });
export const game = defineGame({ state: { global: ${keyed ? "{ points: keyed({ n: Sum() }, teams) }" : "{}"} } });
export const player = deviceClass({ name: "player", params: { team: setup.key(teams) }, state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
player.on("go", player.state.local.n.add(1)).precondition(player.state.local.n.atMost(8));
export default definePackage({ root: "full", classes: [player] });
`;
  assert.deepEqual((await build({}, names(32))).errors, []);
  assert.match((await build({}, names(33))).errors.join("\n"), /most setup names/);
  assert.match((await build({}, names(17, true))).errors.join("\n"), /keyed has at most 16 entries: its names list allows 17/);
});
