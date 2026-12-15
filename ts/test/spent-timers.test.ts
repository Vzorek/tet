import assert from "node:assert/strict";
import { test } from "node:test";
import { buildProject, describe, enginePath, errors, loadEngineModule, type Simulator } from "./pbt/harness.js";

// A timer whose rule the game refuses when it runs out is spent (docs/rules.md#timers), on the devices' engine.

const skip = enginePath() ? false : "the devices' engine is not built (TET_ENGINE)";

type Engine = Simulator & { power(device: number, on: boolean): void; move(device: number, x: number, y: number): void };

const game = (body: string, fields = "", classes = "player") => `import { definePackage, deviceClass, elapsed, Flag, guards, match, number, ring, seconds, sequence, stack, transaction } from "./authoring.js";
export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 50 }, 0), gate: number({ min: 0, max: 9 }, 0)${fields} } } });
const s = player.state.local;
const t = player.timer("t");
player.on("go", t.start(seconds(2)));
player.on("open", s.gate.add(1));
player.on("shut", s.gate.set(0));
${body}
export default definePackage({ root: "partial", classes: [${classes}], adapters: { player: { generic: "./generic.ts" }${
  classes === "player" ? "" : `, shop: { generic: "./shop.ts" }`} } });
`;
const adapter = (cls: string, events: readonly string[]) => `import { defineAdapter } from "./authoring.js";
import type { ${cls} } from "./game.js";
defineAdapter<typeof ${cls}>(game => ({ on: { ${events.map(name => `${name}: () => game.events.${name}()`).join(", ")} }, render(_e, api) { api.text("x"); } }));
`;

/** A device's fields by name, with the package's names table. */
function fieldsOf(names: string, device: { classIndex: number; fields: [number, number][] }): Record<string, number> {
  const named = new Map(names.split("\n").map(line => line.split(" ")).filter(([kind, cls]) => kind === "value" && Number(cls) === device.classIndex)
    .map(([, , code, name]) => [Number(code), name]));
  return Object.fromEntries(device.fields.flatMap(([code, value]) => named.has(code) ? [[named.get(code)!, value]] : []));
}

async function play(body: string, script: (at: (ms: number) => void, sim: Engine, read: (device?: number) => Record<string, number>) => void,
  { fields = "", events = ["go", "open", "shut"], shop = false } = {}): Promise<string> {
  const built = await buildProject({ "/game.ts": game(body, fields, shop ? "player, shop" : "player"), "/generic.ts": adapter("player", events),
    ...shop ? { "/shop.ts": adapter("shop", []) } : {} });
  assert.deepEqual(errors(built).map(describe), []);
  const engine = (await loadEngineModule())!;
  const sim = new engine.TetSimulator(Buffer.from(built.packageBytes!).toString("hex"), JSON.stringify({ seed: 1, trace: false,
    devices: [{ name: "Root", className: "game" }, { name: "P", className: "player", x: 1 },
      ...shop ? [{ name: "S", className: "shop", x: 2 }] : []] })) as Engine;
  try {
    sim.advanceTo(500);
    sim.command("start");
    // Times count from the start of the game, about.
    script(ms => sim.advanceTo(1500 + ms), sim, (device = 1) => fieldsOf(built.names!, JSON.parse(sim.readFrame()).devices[device]));
  } finally { sim.delete(); }
  return built.files["/game.ts"];
}

/** Starts the timer, lets it run out, and only then makes its condition hold: whether the rule ever ran. */
const late = (body: string, options = {}) => new Promise<number>((resolve, reject) => {
  play(body, (at, sim, read) => {
    at(0);
    assert.ok(sim.dispatch(1, "go"));
    at(3500);
    assert.equal(read().t__due, 0, "the timer is spent");
    sim.dispatch(1, "open");
    at(9000);
    resolve(read().n);
  }, options).catch(reject);
});

test("a timer whose rule is refused when it runs out never fires later", { skip }, async () => {
  for (const body of [
    "player.on(t, s.n.add(1)).precondition(s.gate.atLeast(1));",
    "player.on(t, guards().when(s.gate.atLeast(2), s.n.add(2)).when(s.gate.atLeast(1), s.n.add(1)));",
    "player.on(t, match(s.gate).when(1, s.n.add(1)).when(2, s.n.add(2)));",
    "player.on(t, sequence(s.n.add(1), t.start(seconds(2)))).precondition(s.gate.atLeast(1));",
  ]) assert.equal(await late(body), 0, body);
  // It does not refuse: an else, or a step beside that always runs.
  assert.equal(await late("player.on(t, guards().when(s.gate.atLeast(1), s.n.add(1)).else(s.n.add(5)));"), 5);
  assert.equal(await late("player.on(t, [guards().when(s.gate.atLeast(1), s.n.add(1)), s.n.add(7)]);"), 7);
});

test("a spent timer starts anew, and one that restarts itself goes on while its condition holds", { skip }, async () => {
  await play("player.on(t, sequence(s.n.add(1), t.start(seconds(2)))).precondition(s.gate.atLeast(1));", (at, sim, read) => {
    at(0);
    sim.dispatch(1, "open");
    sim.dispatch(1, "go");
    at(5000);
    assert.equal(read().n, 2);
    sim.dispatch(1, "shut");
    at(9000);
    assert.equal(read().n, 2);
    sim.dispatch(1, "open");
    at(14000);
    assert.equal(read().n, 2);
    sim.dispatch(1, "go");
    at(17000);
    assert.equal(read().n, 3);
  });
});

test("a pause only holds a timer up, and a reboot keeps a spent one spent", { skip }, async () => {
  await play("player.on(t, s.n.add(1)).precondition(s.gate.atLeast(1));", (at, sim, read) => {
    at(0);
    sim.dispatch(1, "open");
    sim.dispatch(1, "go");
    sim.command("pause");
    at(6000);
    assert.equal(read().n, 0);
    sim.command("start");
    at(12000);
    assert.equal(read().n, 1);
    sim.dispatch(1, "shut");
    sim.dispatch(1, "go");
    at(16000);
    sim.power(1, false);
    at(17000);
    sim.power(1, true);
    at(20000);
    sim.dispatch(1, "open");
    at(26000);
    assert.equal(read().n, 1);
    assert.equal(read().gate, 1);
  });
});

test("a timer whose rule's action does not fit is spent too", { skip }, async () => {
  // A full stack refuses the event; `pop` frees a place later.
  await play(`player.on("pop", s.list.pop());
player.on("fill", [s.list.append(1), s.list.append(2)]);
player.on(t, [s.list.append(3), s.n.add(1)]);`, (at, sim, read) => {
    at(0);
    sim.dispatch(1, "fill");
    sim.dispatch(1, "go");
    at(4000);
    sim.dispatch(1, "pop");
    at(8000);
    assert.equal(read().n, 0);
    sim.dispatch(1, "go");
    at(12000);
    assert.equal(read().n, 1);
  }, { fields: ", list: stack(2, { max: 9 })", events: ["go", "open", "shut", "pop", "fill"] });
  // A request that passes a field's limit.
  await play(`export const shop = deviceClass({ name: "shop", state: { local: { stock: number({ min: 0, max: 9 }, 5) } } });
player.on("earn", s.n.add(20));
player.on(t, transaction({ onPart: "assumeFailed" }).request(s.n.subtract(10)).response(shop.state.local.stock.subtract(1))).precondition(shop.near);`, (at, sim, read) => {
    at(3000);
    sim.dispatch(1, "go");
    at(7000);
    sim.dispatch(1, "earn");
    at(12000);
    assert.equal(read().n, 20);
    sim.dispatch(1, "go");
    at(17000);
    assert.deepEqual([read().n, read(2).stock], [10, 4]);
  }, { events: ["go", "open", "shut", "earn"], shop: true });
});

test("a timer waits while a trade's held part leaves its rule's test undecided", { skip }, async () => {
  // The shop's response raises `sold`, which its timer's rule tests; the buyer is cut off somewhere in the trade.
  for (const [field, write, holds] of [["sold: Flag()", "sold.raise()", "sold.atLeast(1)"],
    ["list: stack(2, { max: 9 })", "list.append(3)", "list.size().atLeast(1)"]]) {
    const source = `import { definePackage, deviceClass, Flag, number, seconds, stack, transaction } from "./authoring.js";
export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 50 }, 20) } } });
export const shop = deviceClass({ name: "shop", state: { local: { n: number({ min: 0, max: 50 }, 0), ${field} } } });
const t = shop.timer("t");
shop.on("go", t.start(seconds(2)));
shop.on(t, shop.state.local.n.add(1)).precondition(shop.state.local.${holds});
player.on("buy", transaction({ onPart: "assumeSucceeded" }).request(player.state.local.n.subtract(1)).response(shop.state.local.${write})).precondition(shop.near);
export default definePackage({ root: "partial", classes: [player, shop], adapters: { player: { generic: "./generic.ts" }, shop: { generic: "./shop.ts" } } });
`;
    const built = await buildProject({ "/game.ts": source, "/generic.ts": adapter("player", ["buy"]), "/shop.ts": adapter("shop", ["go"]) });
    assert.deepEqual(errors(built).map(describe), []);
    const engine = (await loadEngineModule())!;
    let held = 0;
    for (let cut = 5; cut < 300; cut += 5) {
      const sim = new engine.TetSimulator(Buffer.from(built.packageBytes!).toString("hex"), JSON.stringify({ seed: 1, trace: false,
        devices: [{ name: "Root", className: "game" }, { name: "P", className: "player", x: 1 }, { name: "S", className: "shop", x: 2 }] })) as Engine;
      try {
        const read = () => fieldsOf(built.names!, JSON.parse(sim.readFrame()).devices[2]);
        sim.advanceTo(500);
        sim.command("start");
        sim.advanceTo(5000);
        assert.ok(sim.dispatch(2, "go"));
        sim.advanceTo(6900);
        sim.dispatch(1, "buy");
        sim.advanceTo(6900 + cut);
        sim.power(1, false);
        sim.advanceTo(7600);
        const waits = read().t__due !== 0;
        sim.advanceTo(60_000);
        assert.equal(read().t__due, 0);
        if (waits) {
          held++;
          assert.equal(read().n, 1, `${write}, cut after ${cut} ms`);
        }
      } finally { sim.delete(); }
    }
    assert.ok(held > 0, `${write}: some cut leaves the response held`);
  }
});
