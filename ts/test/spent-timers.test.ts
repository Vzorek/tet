import assert from "node:assert/strict";
import { test } from "node:test";
import { buildProject, describe, enginePath, errors, loadEngineModule, type Simulator } from "./pbt/harness.js";

// A timer that runs out is an event like a press: refused, for whatever reason, it is gone (docs/rules.md#timers). On the
// devices' engine; a full outbox and a failed poll are in test/partial_js_tests.cpp.

const skip = enginePath() ? false : "the devices' engine is not built (TET_ENGINE)";

type Engine = Simulator & { power(device: number, on: boolean): void; move(device: number, x: number, y: number): void };

/** The class `shop` beside `player`, and the player's trade with it, by name, for `n` of its own. */
const shop = `export const shop = deviceClass({ name: "shop", state: { local: { stock: number({ min: 0, max: 99 }, 50) } } });
const pay = (n: number) => transaction({ onPart: "assumeFailed" }).request(s.n.subtract(n)).response(shop.state.local.stock.subtract(1));
`;

const game = (body: string, fields = "", classes = "player") => `import { Bounded, defineGame, definePackage, deviceClass, elapsed, Flag, guards, match, number, ring, run, seconds, sequence, stack, transaction } from "./authoring.js";
export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 50 }, 0), gate: number({ min: 0, max: 9 }, 0)${fields} } } });
const s = player.state.local;
const t = player.timer("t");
player.on("go", t.start(seconds(2)));
player.on("open", s.gate.add(1));
player.on("shut", s.gate.set(0));
${body}
export default definePackage({ root: "${body.includes("Bounded(") ? "full" : "partial"}", classes: [${classes}], adapters: { player: { generic: "./generic.ts" }${
  classes === "player" ? "" : `, shop: { generic: "./shop.ts" }`}${body.includes("defineGame(") ? `, game: { generic: "./root.ts" }` : ""} } });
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
  { fields = "", events = ["go", "open", "shut"], shop = false, root = [] as string[] } = {}): Promise<void> {
  const built = await buildProject({ "/game.ts": game(body, fields, shop ? "player, shop" : "player"), "/generic.ts": adapter("player", events),
    ...shop ? { "/shop.ts": adapter("shop", []) } : {}, ...body.includes("defineGame(") ? { "/root.ts": adapter("game", root) } : {} });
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

test("no timer runs out in a pause, and a reboot keeps a spent one spent", { skip }, async () => {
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

test("a timer whose action or JS callback does not fit is spent, as a press is refused", { skip }, async () => {
  // The rule is the timer's and the press's; "free" ends what refused both, and then only a press applies.
  for (const rule of ["[s.list.append(3), s.n.add(1)]", "run(({ local }) => { local.list.append(3); local.n += 1; })"]) {
    await play(`player.on("fill", [s.list.append(1), s.list.append(2)]);
player.on("free", s.list.pop());
player.on(t, ${rule});
player.on("press", ${rule});`, (at, sim, read) => {
      at(0);
      sim.dispatch(1, "fill");
      sim.dispatch(1, "go");
      at(1900);
      assert.equal(sim.dispatch(1, "press"), false, rule);
      at(2500);
      assert.deepEqual([read().t__due, read().n], [0, 0], rule);
      assert.ok(sim.dispatch(1, "free"));
      at(9000);
      assert.equal(read().n, 0, rule);
      assert.ok(sim.dispatch(1, "press"), rule);
    }, { fields: ", list: stack(2, { max: 9 })", events: ["go", "press", "fill", "free"] });
  }
});

test("a timer refused by its postcondition is spent", { skip }, async () => {
  await play(`const g = defineGame({ state: { global: { hp: Bounded({ min: 0, max: 99 }, 5) } } });
export { g as game };
const hit = [s.n.add(1), g.state.global.hp.subtract(5)];
player.on(t, hit).postcondition(g.state.global.hp.atLeast(1));
player.on("press", hit).postcondition(g.state.global.hp.atLeast(1));
player.on("heal", g.state.global.hp.add(20));`, (at, sim, read) => {
    at(0);
    sim.dispatch(1, "go");
    at(1900);
    assert.equal(sim.dispatch(1, "press"), false);
    at(2500);
    assert.deepEqual([read().t__due, read().n], [0, 0]);
    assert.ok(sim.dispatch(1, "heal"));
    at(9000);
    assert.equal(read().n, 0);
    assert.ok(sim.dispatch(1, "press"));
  }, { events: ["go", "press", "heal"] });
});

test("a timer that starts a trade is spent with nobody near, or past a field's limit", { skip }, async () => {
  await play(`${shop}player.on("earn", s.n.add(20));
player.on(t, pay(10)).precondition(shop.near);
player.on("press", pay(10)).precondition(shop.near);`, (at, sim, read) => {
    at(3000);
    // It has nothing to pay with.
    sim.dispatch(1, "go");
    at(4900);
    assert.equal(sim.dispatch(1, "press"), false);
    at(5500);
    assert.equal(read().t__due, 0);
    sim.dispatch(1, "earn");
    at(9000);
    assert.deepEqual([read().n, read(2).stock], [20, 50]);
    // The shop is gone, and back.
    sim.power(2, false);
    at(50_000);
    sim.dispatch(1, "go");
    at(51_900);
    assert.equal(sim.dispatch(1, "press"), false);
    at(52_500);
    assert.equal(read().t__due, 0);
    sim.power(2, true);
    at(60_000);
    assert.deepEqual([read().n, read(2).stock], [20, 50]);
    sim.dispatch(1, "go");
    at(65_000);
    assert.deepEqual([read().n, read(2).stock], [10, 49]);
  }, { events: ["go", "press", "earn"], shop: true });
});

test("a timer is spent by an open trade as a press is refused by it", { skip }, async () => {
  // Each with a shop that stops answering, so that a trade for 20 of the player's 20 stays open until it is given up.
  const rows: [why: string, rule: string, before: string[]][] = [
    ["its units are reserved", "[s.n.subtract(5), s.m.add(1)]", ["buy"]],
    ["its trade pays with them", "[pay(5), s.m.add(1)]", ["buy"]],
    ["a timeline event waits for the trade", "[pay(0), s.m.add(1)]", ["buy", "round"]],
  ];
  for (const [why, rule, before] of rows) {
    const near = rule.includes("pay(") ? ".precondition(shop.near)" : "";
    await play(`const g = defineGame({ state: { local: { rounds: number({ min: 0, max: 9 }, 0) } } });
export { g as game };
const round = g.timelineEvent("round", {});
g.on("round", round.send({}));
${shop}player.on("earn", s.n.add(20));
player.on("buy", pay(20)).precondition(shop.near);
player.on(round, s.n.set(0));
player.on(t, ${rule})${near};
player.on("press", ${rule})${near};`, (at, sim, read) => {
      at(3000);
      sim.dispatch(1, "earn");
      sim.dispatch(1, "go");
      at(4500);
      sim.power(2, false);
      for (const name of before) assert.ok(sim.dispatch(name === "round" ? 0 : 1, name), `${why}: ${name}`);
      at(4950);
      const m = read().m;
      assert.equal(sim.dispatch(1, "press"), false, why);
      at(5200);
      assert.deepEqual([read().t__due, read().m], [0, m], why);
      at(60_000);
      assert.equal(read().m, m, why);
    }, { fields: ", m: number({ min: 0, max: 9 }, 0)", events: ["go", "press", "earn", "buy"], shop: true, root: ["round"] });
  }
});

test("a timer whose last trade with its neighbor is still open is spent", { skip }, async () => {
  await play(`${shop}player.on(t, [pay(0), s.m.add(1), t.start(seconds(1))]).precondition(shop.near);
player.on("press", [pay(0), s.m.add(1)]).precondition(shop.near);`, (at, sim, read) => {
    at(3000);
    sim.dispatch(1, "go");
    at(4900);
    sim.power(2, false);
    at(5500);
    assert.equal(read().m, 1);
    assert.ok(sim.dispatch(1, "press"));
    assert.equal(sim.dispatch(1, "press"), false);
    at(6500);
    assert.deepEqual([read().t__due, read().m], [0, 2]);
    sim.power(2, true);
    at(60_000);
    assert.equal(read().m, 2);
  }, { fields: ", m: number({ min: 0, max: 9 }, 0)", events: ["go", "press"], shop: true });
});

/** Plays a shop whose response to a buyer, cut off somewhere in the trade, is `respond`; `check` is told of each cut. */
async function cuts(rule: string, respond: string, check: (at: (ms: number) => void, sim: Engine, read: () => Record<string, number>) => void): Promise<void> {
  const source = `import { definePackage, deviceClass, Flag, number, seconds, transaction } from "./authoring.js";
export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 50 }, 20) } } });
export const shop = deviceClass({ name: "shop", state: { local: { n: number({ min: 0, max: 50 }, 0), sold: Flag() } } });
const t = shop.timer("t");
shop.on("go", t.start(seconds(2)));
shop.on(t, shop.state.local.n.add(1))${rule};
shop.on("press", shop.state.local.n.add(10))${rule};
player.on("buy", transaction({ onPart: "assumeSucceeded" }).request(player.state.local.n.subtract(1)).response(${respond})).precondition(shop.near);
export default definePackage({ root: "partial", classes: [player, shop], adapters: { player: { generic: "./generic.ts" }, shop: { generic: "./shop.ts" } } });
`;
  const built = await buildProject({ "/game.ts": source, "/generic.ts": adapter("player", ["buy"]), "/shop.ts": adapter("shop", ["go", "press"]) });
  assert.deepEqual(errors(built).map(describe), []);
  const engine = (await loadEngineModule())!;
  for (let cut = 5; cut < 300; cut += 5) {
    const sim = new engine.TetSimulator(Buffer.from(built.packageBytes!).toString("hex"), JSON.stringify({ seed: 1, trace: false,
      devices: [{ name: "Root", className: "game" }, { name: "P", className: "player", x: 1 }, { name: "S", className: "shop", x: 2 }] })) as Engine;
    try {
      sim.advanceTo(500);
      sim.command("start");
      sim.advanceTo(5000);
      assert.ok(sim.dispatch(2, "go"));
      sim.advanceTo(6700);
      sim.dispatch(1, "buy");
      sim.advanceTo(6700 + cut);
      sim.power(1, false);
      check(ms => sim.advanceTo(5000 + ms), sim, () => fieldsOf(built.names!, JSON.parse(sim.readFrame()).devices[2]));
    } finally { sim.delete(); }
  }
}

test("a test that a held part leaves open spends a timer as it refuses a press", { skip }, async () => {
  let refused = 0, settled = 0;
  await cuts(".precondition(shop.state.local.sold.atLeast(1))", "shop.state.local.sold.raise()", (at, sim, read) => {
    at(2000);
    const applied = sim.dispatch(2, "press");
    at(2500);
    assert.equal(read().t__due, 0);
    assert.equal(read().n, applied ? 11 : 0);
    at(60_000);
    assert.equal(read().n, applied ? 11 : 0);
    refused += applied ? 0 : 1;
    settled += !applied && read().sold ? 1 : 0;
  });
  assert.ok(refused > 0 && settled > 0, "some cut leaves the response held, and it settles once the timer is spent");
});

test("a held part that starts a timer starts it anew when it settles, also one spent meanwhile", { skip }, async () => {
  let spent = 0;
  await cuts("", "[shop.state.local.sold.raise(), t.start(seconds(1))]", (at, _sim, read) => {
    at(2500);
    const { n, t__due } = read();
    at(60_000);
    const end = read();
    assert.equal(end.t__due, 0);
    // Its time passed while it was held: it fires right after, once.
    if (!n && !t__due) {
      spent++;
      assert.deepEqual([end.sold, end.n], [1, 1]);
    }
  });
  assert.ok(spent > 0, "some cut leaves the response held when the timer runs out");
});

test("the root's own timer is spent too", { skip }, async () => {
  await play(`const g = defineGame({ state: { local: { gate: number({ min: 0, max: 9 }, 0), n: number({ min: 0, max: 9 }, 0) } } });
export { g as game };
const own = g.timer("own");
g.on("go", own.start(seconds(2)));
g.on("open", g.state.local.gate.add(1));
g.on(own, g.state.local.n.add(1)).precondition(g.state.local.gate.atLeast(1));
player.on(t, s.n.add(1));`, (at, sim, read) => {
    at(0);
    sim.dispatch(0, "go");
    at(2500);
    assert.equal(read(0).own__due, 0);
    sim.dispatch(0, "open");
    at(9000);
    assert.equal(read(0).n, 0);
    sim.dispatch(0, "go");
    at(12_000);
    assert.equal(read(0).n, 1);
  }, { root: ["go", "open"] });
});

test("a timeline event placed before a spent timer leaves it spent, also after a reboot", { skip }, async () => {
  await play(`const g = defineGame({ state: { local: { sent: number({ min: 0, max: 9 }, 0) } } });
export { g as game };
const storm = g.timelineEvent("storm", {}, { late: "atItsTime" });
g.on("storm", storm.send({}));
player.on("mark", s.m.add(1));
player.on(storm, [s.gate.set(1), s.seen.set(s.m)]);
player.on(t, s.n.add(1)).precondition(s.gate.atLeast(1));`, (at, sim, read) => {
    at(3000);
    sim.dispatch(1, "mark");
    sim.move(1, 1_000_000, 0);
    at(5000);
    assert.ok(sim.dispatch(0, "storm"));
    at(6000);
    sim.dispatch(1, "mark");
    sim.dispatch(1, "go");
    at(9000);
    assert.deepEqual([read().t__due, read().gate, read().n], [0, 0, 0]);
    sim.move(1, 1, 0);
    at(60_000);
    const { seen, gate, n, m, t__due } = read();
    assert.deepEqual({ seen, gate, n, m, t__due }, { seen: 1, gate: 1, n: 0, m: 2, t__due: 0 });
    sim.power(1, false);
    at(61_000);
    sim.power(1, true);
    at(70_000);
    assert.deepEqual([read().seen, read().gate, read().n, read().t__due], [1, 1, 0, 0]);
  }, { fields: ", m: number({ min: 0, max: 9 }, 0), seen: number({ min: 0, max: 9 }, 0)", events: ["go", "mark"], root: ["storm"] });
});

test("a timer has an event that spends it, unless nothing refuses its rule", async () => {
  const spends = async (body: string, classes = "player") => {
    const built = await buildProject({ "/game.ts": game(body, "", classes), "/generic.ts": adapter("player", ["go"]),
      ...classes === "player" ? {} : { "/shop.ts": adapter("shop", []) } });
    assert.deepEqual(errors(built).map(describe), []);
    return built.names!.includes("refused");
  };
  assert.equal(await spends("player.on(t, [s.n.add(1), s.gate.set(2)]);"), false);
  assert.equal(await spends("player.on(t, s.n.add(1)).precondition(s.gate.atLeast(1));"), true);
  assert.equal(await spends("player.on(t, [s.n.add(1), t.start(seconds(2))]);"), true);
  // An open trade may hold back what it writes.
  assert.equal(await spends(`${shop}player.on(t, s.n.add(1));\nplayer.on("buy", pay(1)).precondition(shop.near);`, "player, shop"), true);
});
