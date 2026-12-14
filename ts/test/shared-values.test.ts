import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { runInNewContext } from "node:vm";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// Shared values (docs/state.md): how a game declares, tests and changes them, the logic the build
// emits, and what it refuses.
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function build(values: string, events: string, options = "", view?: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-shared-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true }, include: ["game.ts"],
    }));
    await writeFile(join(dir, "game.ts"), `import { all, definePackage, conserved, defineGame, deviceClass, event, guards, invariant, literal, match, observe, random, run, seconds, total, transaction, Bounded, Flag, Latest, Max, Min, Sum, number } from ${
      JSON.stringify(authoring)};
export const game = defineGame({ state: { global: { ${values} } } });
export const a = deviceClass({ name: "a", state: { local: { n: number({ min: 0, max: 100 }, 0) }, neighborhood: { open: number({ min: 0, max: 1 }, 1) } } });
const v = game.state.global;
${events}
export default definePackage({ ${options.includes("classes:") ? "" : "classes: [a],"} ${options} });
`);
    if (view) await writeFile(join(dir, "view.ts"), view);
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 0 });
    const texts = (category: ts.DiagnosticCategory) => result.diagnostics.filter(item => item.category === category)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    const logic = async (code: number) => result.files.length ? await readFile(join(dir, "out", `class-${code}.js`), "utf8") : "";
    const invariants = result.files.find(file => file.endsWith("invariants.js"));
    const names = result.namesFile ? await readFile(result.namesFile, "utf8") : "";
    return { names, invariants: invariants ? await readFile(invariants, "utf8") : "", errors: texts(ts.DiagnosticCategory.Error), warnings: texts(ts.DiagnosticCategory.Warning), a: await logic(1), root: await logic(2) };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

const hp = "hp: Bounded({ min: 0, max: 1000 }, 900)";
const refused = async (values: string, events: string, message: RegExp, options?: string, view?: string) => {
  const { errors } = await build(values, events, options, view);
  assert.match(errors.join("\n"), message);
};

test("every kind of value of the game is declared in its state and changed and tested by a device's events", async () => {
  const { errors, a, root } = await build(`${hp}, sum: Sum(), top: Max({ min: 1, max: 9 }),
    low: Min({ min: 1, max: 9 }), last: Latest({ min: 0, max: 5 }, 2)`, `
const hit = a.input("hit", { amount: event.u32(0, 10) });
a.on(hit, [v.hp.subtract(hit.amount), v.hp.add(3), a.state.local.n.add(1)]).precondition(all(v.hp.atLeast(1), v.sum.atMost(a.state.local.n)));
a.on("rest", [v.sum.add(a.state.local.n), v.top.max(7), v.low.min(2), v.last.set(5)]);
a.on("pick", guards().when(v.hp.atLeast(500), v.sum.add(1)).when(v.hp.atMost(499), v.sum.add(2)));
a.every(seconds(5), v.hp.subtract(1)).precondition(v.hp.atLeast(1));`);
  assert.deepEqual(errors, []);

  // Slots in name order: hp, last, low, sum, top.
  for (const line of ["api.field([5, 900, 0, 1000], 3);", "api.field([4, 2, 0, 5], 3);", "api.field([2, 9, 1, 9], 3);",
    "api.field([0, 0, 0, 2147483647], 3);", "api.field([1, 1, 1, 9], 3);"]) {
    assert.ok(a.includes(line) && root.includes(line), line);
  }

  for (const line of ["!(n.read(0, 5, 1) < 1) && !(n.read(3, 7, n.read(0)) > n.read(0))", "n.set(0, n.capture(1, 0), 5);", "n.set(0, 3, 4);",
    "n.set(3, n.read(0), 4);", "n.set(4, 7, 4);", "n.set(2, 2, 4);", "n.set(1, 5, 4);",
    "!(n.read(0, 5) < 500)", "!(n.read(0, 7) > 499)"]) assert.ok(a.includes(line), `${line}\n${a}`);

  assert.doesNotMatch(a, /contribute/);
});

test("a shared value needs a full root, with or without live corrections", async () => {
  await refused(hp, "", /partial root cannot have Bounded "hp" of the game: any device may lower it or overwrite it/, 'root: "partial"');
  await refused("low: Min({ min: 0, max: 9 })", "", /partial root cannot have Min "low" of the game: nothing there keeps a minimum/, 'root: "partial"');
  // Under live corrections the merge may also change the device's own state.
  const live = await build(hp, 'a.on("e", [v.hp.add(1), a.state.local.n.add(1)]).precondition(v.hp.atMost(999), a.state.local.n.set(0));',
    'root: "full", corrections: "liveCorrections"');
  assert.deepEqual(live.errors, []);
  await refused(hp, 'a.on("e", [v.hp.add(1), a.state.local.n.add(1)]).precondition(v.hp.atMost(999), a.state.local.n.set(0));',
    /changes only values of the game, and its own state only under corrections: "liveCorrections"/, 'root: "full"');
});

test("only the game declares one, and only events use it, the root's too", async () => {
  await refused(hp, 'export const b = deviceClass({ name: "b", state: { global: { x: Max({ min: 0, max: 9 }) } } });', /Type 'SharedValueCodec<SharedMaxField>' is not assignable/, "classes: [a, b]");
  const only = /A reaction to a timeline event neither tests nor changes a value of the game/;
  await refused(hp, 'const t = game.timelineEvent("t", {}); game.on("e", t.send({})); a.on(t, v.hp.add(1));', only);
  await refused(hp, 'const t = game.timelineEvent("t", {}); game.on("e", t.send({})); a.on(t, a.state.local.n.add(1)).precondition(v.hp.atLeast(1));', only);
  const { errors, root } = await build(hp, 'const t = game.timelineEvent("t", {}); game.on("e", [v.hp.add(9), t.send({})]).precondition(v.hp.atMost(0));');
  assert.deepEqual(errors, []);
  for (const line of ["!(n.read(0, 7, 0) > 0)", "n.set(0, 9, 4);"]) assert.ok(root.includes(line), root);
});

test("an event changes shared values at most four times", async () => {
  await refused(hp, `a.on("e", [${"v.hp.add(1), ".repeat(5)}]);`, /changes values of the game at most 4 times/);
});

test("a JS callback changes one through its api, and reads what its event recorded", async () => {
  const values = `${hp}, sum: Sum(), top: Max({ min: 0, max: 9 }), low: Min({ min: 0, max: 9 }), last: Latest({ min: 0, max: 9 })`;
  const { errors, a, root } = await build(values, `
const look = a.input("look", { hp: observe.global(v.hp) });
a.on(look, run(({ inputs, local, api }) => { local.n = inputs.hp; api.add.sum(1); api.add.hp(2); api.subtract.hp(3); api.max.top(4); api.min.low(5); api.set.last(6); }))
  .precondition(all(look.hp.atLeast(1), run(({ inputs }) => inputs.hp > 2)));
a.onEnter(a.near, run(({ api }) => { api.add.sum(1); }));
game.on("e", run(({ api }) => { api.set.last(1); }));`);
  assert.deepEqual(errors, []);
  assert.ok(a.includes("api.observe(2, 1, 0, 1000, 8, 0, 0, 0);"), a);
  // sum only grows and nothing reads it exactly, so it is an LVar (docs/state.md#how-a-value-is-kept): the api adds to it
  // as a contribution, not as an operation of a shared value.
  const effects = String.raw`e\tadd\thp\t0\t0\tsubtract\thp\t0\t0\tset\tlast\t1\t0\tmin\tlow\t2\t0\tmax\ttop\t3\t0`;
  assert.ok(a.includes(effects) && root.includes(effects), a);
  assert.ok(a.includes(String.raw`s\tsum\t0\t1`), a);
  await refused(hp, 'a.on("e", run(({ api }) => { api.set.hp(1); }));', /No Latest of the game "hp"/);
  await refused(hp, 'a.on("e", run(({ api }) => { api.read.hp(); }));', /No value of the game "hp"/);
  // Only what may change one has it in its api.
  await refused(hp, `export const b = deviceClass({ name: "b", state: { local: { m: number({ min: 0, max: 9 }, 0) } } });
a.on("e", transaction({ onPart: "assumeFailed" }).request(run(() => true), run(({ api }) => { api.add.hp(1); })).response(b.state.local.m.add(1))).precondition(b.near);`,
  /No value of the game that adds "hp"/, "classes: [a, b]");
  await refused(hp, 'game.on("e", run(({ global }) => { global.hp = 1; }));', /Property 'hp' does not exist/);
});

test("an event computes with the value it recorded", async () => {
  const { errors, a } = await build(hp, `a.on("e", a.state.local.n.set(observe.global(v.hp))).precondition(observe.global(v.hp).atMost(100));
game.on("r", v.hp.add(1)).precondition(observe.global(v.hp).atLeast(1));`);
  assert.deepEqual(errors, []);
  assert.ok(a.includes("api.observe(1, 1, 0, 1000, 8, 0, 0, 0);") && a.includes("n.capture(1, 0) <= 100") && a.includes("n.set(0, n.capture(1, 0));"), a);
});

test("ticks, encounters, arms, params and neighbors' values go with one; each arm's event keeps the rule's precondition", async () => {
  const { errors, a } = await build(`${hp}, sum: Sum()`, `
a.onEnter(a.near.where(a.state.neighborhood.open.atLeast(1)), (self, other) => guards().when(v.hp.atLeast(10), v.sum.add(other.state.open)).else(v.hp.subtract(1)));
a.every(seconds(2), v.sum.add(a.near.max(a.state.neighborhood.open))).precondition(all(v.hp.atLeast(a.near.count()), a.state.local.n.atLeast(1)));
a.on("pick", match(a.state.local.n).when(1, v.sum.add(1)).when(2, v.sum.add(2))).precondition(v.hp.atLeast(5));`);
  assert.deepEqual(errors, []);
  // An arm is an event of its own code, whose guard holds the rule's precondition and the arm's test.
  for (const value of [1, 2]) {
    const guard = a.split("\n").find(line => line.includes("if (phase === 0)") && line.includes("(n.read(0, 5, 5) < 5)") && line.includes(`n.read(0) === ${value}`));
    assert.ok(guard, a);
  }
  for (const line of ["!(n.read(0, 5) < 10)", "!(n.read(0, 5, n.capture("]) assert.ok(a.includes(line), `${line}\n${a}`);
});

test("a merge changes shared values by what is fixed or recorded; anything else is refused", async () => {
  const test = "v.hp.atLeast(1)", hit = "v.hp.subtract(5)";
  const { errors, a, root, names } = await build(`${hp}, sum: Sum()`, `
const hit = a.input("hit", { amount: event.u32(0, 10) });
a.on(hit, v.hp.subtract(hit.amount)).precondition(all(${test}, a.state.local.n.atLeast(0)), [v.hp.subtract(1), v.sum.add(hit.amount)], "auto");
a.on("low", ${hit}).precondition(${test}, v.sum.add(1), "manualLowSeverity");
a.on("none", ${hit}).precondition(${test}, []);
a.on("plain", ${hit}).precondition(${test});
game.on("r", ${hit}).precondition(${test}, v.sum.add(2), "manualHighSeverity");`);
  assert.deepEqual(errors, []);
  // Events 1 to 4; a merge's code comes after every entry's.
  assert.deepEqual([...a.matchAll(/api\.merge\((.*)\);/g)].map(item => item[1]), ["1, 5, 0", "2, 6, 2", "3, 7, 1"]);
  assert.deepEqual([...root.matchAll(/api\.merge\((.*)\);/g)].map(item => item[1]), ["1, 2, 1"]);
  for (const line of ["n.set(0, 1, 5);", "n.set(1, n.capture(1, 0), 4);", "n.set(1, 1, 4);"]) assert.ok(a.includes(line), `${line}\n${a}`);
  for (const line of ["shared 0 hp", "shared 1 sum", "event 0 1 hit", "event 1 1 r"]) assert.ok(names.split("\n").includes(line), `${line}\n${names}`);

  const own = "a.state.local.n.add(1)";
  for (const [events, message] of [
    [`a.on("e", ${hit}).precondition(${test}, ${own});`, /The merge of event "e" changes the a's own state, which is not supported yet/],
    [`a.on("e", [${hit}, ${own}]).precondition(${test}, ${hit});`, /The action of event "e" also changes the a's own state, which a merge cannot take back yet/],
    [`a.on("e", ${hit}).precondition(${test}, v.hp.subtract(a.state.local.n));`, /An amount in the merge of event "e" is the a's own state/],
    [`a.on("e", ${hit}).precondition(${test}, run(({ api }) => { api.add.hp(1); }));`, /The merge of event "e" runs a JS callback/],
    [`a.on("e", ${hit}).precondition(${test}, guards().when(v.hp.atLeast(2), ${hit}));`, /The merge of event "e" branches/],
    [`a.on("e", ${hit}).precondition(a.state.local.n.atLeast(1), ${hit});`, /The merge of event "e" would never run: only tests of values of the game are checked/],
    [`a.on("e", ${hit}).precondition(${test}, [${Array(5).fill(hit).join(", ")}]);`, /The merge of event "e" changes values of the game at most 4 times/],
    [`const draw = random.capture({ roll: random.u32(1, 6) }); a.on("e", v.hp.subtract(draw.roll)).precondition(${test}, v.hp.subtract(draw.roll));`,
      /An amount in the merge of event "e" is a random draw, which is not recorded/],
    [`a.on("e", ${hit}).precondition(${test}, undefined, "auto");`, /An application says who applies the merge: there is none/],
    [`a.on("e", ${hit}).precondition(${test}, ${hit}, "sometimes" as "auto");`, /The application of a merge is "auto", "manualHighSeverity", "manualLowSeverity"/],
    [`a.every(seconds(5), ${hit}).precondition(${test}, ${hit});`, /A merge is not built for ticks, reactions and request rules: only an event has one/],
  ] as const) await refused(hp, events, message);
});

test("a postcondition tests shared values after the action; it has the merge of a precondition, and its refusals", async () => {
  const test = "v.hp.atLeast(1)", hit = "v.hp.subtract(5)";
  const { errors, a, root } = await build(`${hp}, sum: Sum()`, `
const hit = a.input("hit", { amount: event.u32(0, 10) });
a.on(hit, v.hp.subtract(hit.amount)).precondition(a.state.local.n.atLeast(1)).postcondition(all(${test}, v.sum.atMost(hit.amount)), v.sum.add(hit.amount), "auto");
a.on("low", guards().when(v.hp.atLeast(9), ${hit}).else(v.sum.add(1))).precondition(v.sum.atMost(3)).postcondition(${test});
a.every(seconds(5), ${hit}).postcondition(${test});
game.on("r", ${hit}).postcondition(${test}, [], "manualLowSeverity");`);
  assert.deepEqual(errors, []);
  // After the action, whose guard does not hold it.
  assert.match(a, /n\.set\(0, n\.capture\(1, 0\), 5\);\s+n\.read\(0, 8, 1\);\s+n\.read\(1, 9, n\.capture\(1, 0\)\);\s+return true;/);
  assert.equal(a.match(/n\.read\(0, 8, 1\);/g)!.length, 4, "each arm's and the tick's too");
  assert.deepEqual([...a.matchAll(/api\.merge\((.*)\);/g)].map(item => item[1]!.split(", ")[2]), ["0"]);
  assert.match(root, /n\.read\(0, 8, 1\);/);
  assert.match(root, /api\.merge\(1, 2, 2\);/);

  const own = "a.state.local.n.add(1)", t = `const t = game.timelineEvent("t", {}); game.on("e", t.send({}));`;
  for (const [events, message] of [
    [`a.on("e", ${hit}).postcondition(a.state.local.n.atLeast(1));`, /The postcondition of event "e" tests more than values of the game/],
    [`a.on("e", ${hit}).postcondition(all(${test}, run(() => true)));`, /The postcondition of event "e" tests more than values of the game/],
    [`a.on("e", ${hit}).postcondition(v.hp.atLeast(a.state.local.n));`, /A bound in the postcondition of event "e" is the a's own state/],
    [`a.on("e", [${hit}, ${own}]).postcondition(${test}, ${hit});`, /The action of event "e" also changes the a's own state, which a merge cannot take back yet/],
    [`a.on("e", ${hit}).postcondition(${test}, ${own});`, /The merge of event "e" changes the a's own state/],
    [`a.on("e", ${hit}).postcondition(${test}, undefined, "auto");`, /An application says who applies the merge: there is none/],
    [`a.on("e", ${hit}).postcondition(${test}).postcondition(${test});`, /A rule has one postcondition/],
    [`a.on("e", ${hit}).precondition(${test}, []).postcondition(${test}, []);`, /A rule has one merge/],
    [`a.on("e", ${hit}).precondition(${test}).postcondition(${test}, []);`, /The merge of event "e" would not say which condition failed/],
    [`a.on("e", ${hit}).precondition(${test}, []).postcondition(${test});`, /The merge of event "e" would not say which condition failed/],
    [`a.on("e", ${hit}).precondition(a.state.local.n.atLeast(1), []).postcondition(${test});`, /The merge of event "e" would never run/],
    [`a.every(seconds(5), ${hit}).postcondition(${test}, ${hit});`, /A merge is not built for ticks/],
    [`${t} a.on(t, ${own}).postcondition(${test});`, /A postcondition is not built for reactions and request rules/],
  ] as const) await refused(hp, events, message);
});

test("a transaction changes none in its halves, but one beside it", async () => {
  const start = (half: string) => `export const b = deviceClass({ name: "b", state: { local: { m: number({ min: 0, max: 9 }, 0) } } });
a.onEnter(b, ${half});`;
  const options = "classes: [a, b]", refusedHere = /A transaction's halves change their own two devices: change a value of the game beside it/;
  await refused(hp, start('transaction({ onPart: "assumeFailed" }).request(a.state.local.n.add(1)).response(v.hp.add(1))'), refusedHere, options);
  await refused(hp, start('transaction({ onPart: "assumeFailed" }).request([a.state.local.n.add(1), v.hp.add(1)])'), refusedHere, options);
  await refused(hp, start('transaction({ onPart: "assumeFailed" }).request(a.state.local.n.add(1)).response(v.hp.atLeast(1), [])'), refusedHere, options);
  const { errors, a } = await build(hp, start('[transaction({ onPart: "assumeFailed" }).request(v.hp.atLeast(1), a.state.local.n.add(1)).response(b.state.local.m.add(1)), v.hp.add(2)]'), options);
  assert.deepEqual(errors, []);
  assert.ok(a.includes("n.set(0, 2, 4);") && a.includes("n.start(1") && a.includes("!(n.read(0, 5) < 1)"), a);
});

test("what only grows and is tested by a threshold is an LVar under either root; any other use makes it shared", async () => {
  // docs/state.md#how-a-value-is-kept
  const values = "e: Flag(), s: Sum()", change = 'a.on("x", [v.e.raise(), a.state.local.n.add(1)]).precondition(v.s.atLeast(2)); a.on("y", run(({ api }) => { api.raise.e(); api.add.s(1); }));';
  const full = await build(values, change, 'root: "full"'), partial = await build(values, change, 'root: "partial"');
  assert.deepEqual([full.errors, partial.errors], [[], []]);
  for (const built of [full, partial]) {
    for (const line of ["n.contribute(0, 0, 1);", "n.lvar(1, 0) >= 2"]) assert.ok(built.a.includes(line), `${line}\n${built.a}`);
    assert.ok(!built.a.includes("], 3);"), built.a);
  }

  // atMost, an exact read and a merge that changes it each make it a shared value, which a full root orders.
  for (const use of ['a.on("z", a.state.local.n.add(1)).precondition(v.s.atMost(2));',
    'const look = a.input("look", { s: observe.global(v.s) }); a.on(look, a.state.local.n.set(look.s));',
    'a.on("z", a.state.local.n.add(1)).precondition(v.e.atMost(0), v.s.add(1));']) {
    const shared = await build(values, `${change}\n${use}`, 'root: "full", corrections: "liveCorrections"');
    assert.deepEqual(shared.errors, [], use);
    assert.ok(shared.a.includes("api.field([0, 0, 0, 2147483647], 3);"), `${use}\n${shared.a}`);
  }
  await refused(values, 'a.on("z", a.state.local.n.add(1)).precondition(v.s.atMost(2));', /A game with a partial root cannot have atMost of a value of the game/, 'root: "partial"');
  await refused(values, 'const look = a.input("look", { s: observe.global(v.s) }); a.on(look, a.state.local.n.set(look.s));',
    /A game with a partial root cannot have observe.global of "s" of the game: it reads the exact number/, 'root: "partial"');
  await refused(values, 'a.on("z", a.state.local.n.add(1)).precondition(v.e.atMost(0), v.s.add(1));',
    /A game with a partial root cannot have the merge action of event "z"/, 'root: "partial"');
  await refused("b: Bounded({ min: 0, max: 9 }, 0)", 'a.on("z", v.b.add(1));', /A game with a partial root cannot have Bounded "b" of the game: any device may lower it/, 'root: "partial"');
});

test("an invariant reads one in the game's state", async () => {
  const declared = `invariants: [invariant("alive", game => game.game.every(({ state }) => state.hp > 0)),
    invariant("damage", total(v.hp, a.state.local.n).atMost(1000)), invariant("as made", conserved(v.hp, a.state.local.n))]`;
  const { errors, invariants } = await build(hp, 'game.invariant("not whole", state => state.hp < 1000);', declared);
  assert.deepEqual(errors, []);
  const { names, shared, check } = runInNewContext(invariants) as {
    names: string[]; shared: string[]; check: (game: unknown, start: (type: number, index: number) => number) => [number][];
  };
  assert.deepEqual([...shared], ["hp"]);
  const broken = (value: number, n: number) => [...check({
    game: [{ id: 1, state: { hp: value } }], a: [{ id: 2, state: { n } }],
  }, () => 0)].map(([index]) => names[index]);
  assert.deepEqual(broken(900, 0), []);
  assert.deepEqual(broken(0, 0), ["alive", "as made"]);
  assert.deepEqual(broken(1000, 1), ["not whole", "damage", "as made"]);
});

test("a class's adapter shows one, by its name, once it names the game", async () => {
  const show = (name: string, adapter = "[typeof a, typeof game]") => `import { defineAdapter } from ${JSON.stringify(authoring)};
import type { a, game } from "./game.js";
defineAdapter<${adapter}>(game => ({ on: {}, render: (_event, api) => api.text("" + ${name}) }));`;
  const of = (cls: string) => `adapters: { ${cls}: { generic: "./view.ts" } }`;
  assert.deepEqual((await build(hp, "", of("a"), show("game.state.global.hp.get()"))).errors, []);
  await refused(hp, "", /Property 'ph' does not exist/, of("a"), show("game.state.global.ph.get()"));
  await refused(hp, "", /Property 'global' does not exist/, of("a"), show("game.state.global.hp.get()", "typeof a"));
  assert.deepEqual((await build(hp, "", of("game"), show("(({ global: { hp } }) => hp.get())(game.state)", "typeof game"))).errors, []);
});
