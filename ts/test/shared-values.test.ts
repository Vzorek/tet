import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// Shared values (tet/docs/shared-state.md): how a game declares, tests and changes them, the logic the build
// emits, and what it refuses.
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function build(values: string, events: string, options = "", view?: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-shared-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true }, include: ["game.ts"],
    }));
    await writeFile(join(dir, "game.ts"), `import { all, definePackage, DeviceClass, environment, event, global, guards, highest, invariant, local, object, observe, run, seconds } from ${
      JSON.stringify(authoring)};
export const root = new DeviceClass("root", { state: object({ ${values} }) }, { singleton: true });
export const a = new DeviceClass("a", { state: object({ n: local.number({ min: 0, max: 100 }, 0) }) });
const v = root.state;
${events}
export default definePackage({ ${options.includes("classes:") ? "" : "classes: [root, a],"} ${options} });
`);
    if (view) await writeFile(join(dir, "view.ts"), view);
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { timeoutMs: 0 });
    const texts = (category: ts.DiagnosticCategory) => result.diagnostics.filter(item => item.category === category)
      .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    const logic = async (code: number) => result.files.length ? await readFile(join(dir, "out", `class-${code}.js`), "utf8") : "";
    return { errors: texts(ts.DiagnosticCategory.Error), warnings: texts(ts.DiagnosticCategory.Warning), a: await logic(1), root: await logic(2) };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

const hp = "hp: global.Bounded({ min: 0, max: 1000 }, 900)";
const refused = async (values: string, events: string, message: RegExp, options?: string, view?: string) => {
  const { errors } = await build(values, events, options, view);
  assert.match(errors.join("\n"), message);
};

test("every kind of shared value is declared in the singleton class and changed and tested by a device's events", async () => {
  const { errors, a, root } = await build(`${hp}, sum: global.Sum(), top: global.Max({ min: 1, max: 9 }),
    low: global.Min({ min: 1, max: 9 }), last: global.Latest({ min: 0, max: 5 }, 2)`, `
const inputs = event.capture({ amount: event.u32(0, 10) });
a.registerEvent("hit", inputs, all(v.hp.atLeast(1), v.sum.atMost(a.state.n)), [v.hp.subtract(inputs.amount), v.hp.add(3), a.state.n.add(1)]);
a.registerEvent("rest", [v.sum.add(a.state.n), v.top.max(7), v.low.min(2), v.last.set(5)]);
a.registerEvent("pick", guards([v.hp.atLeast(500), v.sum.add(1)], [v.hp.atMost(499), v.sum.add(2)]));
a.tick("burn", seconds(5), v.hp.atLeast(1), v.hp.subtract(1));`);
  assert.deepEqual(errors, []);

  // Slots in name order: hp, last, low, sum, top.
  for (const line of ["api.field([5, 900, 0, 1000], 3);", "api.field([4, 2, 0, 5], 3);", "api.field([2, 9, 1, 9], 3);",
    "api.field([0, 0, 0, 2147483647], 3);", "api.field([1, 1, 1, 9], 3);"]) {
    assert.ok(a.includes(line) && root.includes(line), line);
  }

  for (const line of ["!(n.read(0, 5) < 1) && !(n.read(3, 5) > n.read(0))", "n.set(0, n.capture(1, 0), 5);", "n.set(0, 3, 4);",
    "n.set(3, n.read(0), 4);", "n.set(4, 7, 4);", "n.set(2, 2, 4);", "n.set(1, 5, 4);",
    "!(n.read(0, 5) < 500)", "!(n.read(0, 5) > 499)"]) assert.ok(a.includes(line), `${line}\n${a}`);

  assert.doesNotMatch(a, /contribute/);
});

test("a shared value needs a full root, whose local effects are final", async () => {
  await refused(hp, "", /partial root cannot have shared value "hp": any device may lower it or overwrite it/, 'root: "partial"');
  await refused("sum: global.Sum()", "", /partial root cannot have shared value "sum": there, declare it as environment\.GCounter/, 'root: "partial"');
  await refused("low: global.Min({ min: 0, max: 9 })", "", /partial root cannot have shared value "low": no LVar that keeps a minimum is built/, 'root: "partial"');
  await refused(hp, 'a.registerEvent("e", a.state.n.atLeast(0), v.hp.add(1), a.state.n.set(0));', /Shared values need remoteReconciliation: "never"/,
    'root: "full", remoteReconciliation: "always"');
});

test("only the singleton class declares one, and only events use it, the root's too", async () => {
  await refused(hp, 'export const b = new DeviceClass("b", { state: object({ x: global.Sum() }) });', /Declare shared values in the singleton class's state/, "classes: [root, a, b]");
  const only = /Only events read and change shared values yet/;
  await refused(hp, 'const t = root.timelineEvent("t", {}); root.registerEvent("e", t.push({})); a.on(t, v.hp.add(1));', only);
  await refused(hp, 'const t = root.timelineEvent("t", {}); root.registerEvent("e", t.push({})); a.on(t, v.hp.atLeast(1), a.state.n.add(1));', only);
  const { errors, root } = await build(hp, 'root.registerEvent("e", v.hp.atMost(0), v.hp.add(9));');
  assert.deepEqual(errors, []);
  for (const line of ["!(n.read(0, 5) > 0)", "n.set(0, 9, 4);"]) assert.ok(root.includes(line), root);
});

test("an event changes shared values at most four times", async () => {
  await refused(hp, `a.registerEvent("e", [${"v.hp.add(1), ".repeat(5)}]);`, /changes shared values at most 4 times/);
});

test("a JS callback does not reach one, by whatever way the build can see", async () => {
  const text = /JS callback does not read or change shared value "hp"/;
  await refused(hp, 'a.registerEvent("e", run(({ api }) => api.add("hp", 1)));', text);
  await refused(hp, 'a.registerEvent("e", run(({ api }) => { if (api.read("hp") > 1) api.schedule("e", 1000); }));', text);
  await refused(hp, 'const name = "hp"; a.registerEvent("e", run(({ api }) => { api.add(name, 1); }));', text);
  await refused(hp, 'a.registerEvent("e", run(({ api }) => { const { add } = api; add("hp", 1); }));', text);
  await refused(hp, 'a.registerEvent("e", run(({ api: { add } }) => { add("hp", 1); }));', text);
  await refused(hp, `import type { CallbackApi } from ${JSON.stringify(authoring)};
const bump = (api: CallbackApi, by: number) => api.add("hp", by);
a.registerEvent("e", run(({ api }) => { bump(api, 2); }));`, text);
  await refused(hp, 'root.registerEvent("e", run(({ global }) => { global.hp = 1; }));', /Property 'hp' does not exist/);
  // Nor does an event record one yet.
  await refused(hp, 'a.registerEvent("e", event.capture({ x: observe.global(v.hp) }), a.state.n.add(1));', /'BoundedField' is not assignable/);
  // Another object's method is none of the api's.
  const { errors } = await build(hp, 'a.registerEvent("e", run(({ local }) => { const seen = { add: (name: string) => name.length }; local.n = seen.add("hp"); }));');
  assert.deepEqual(errors, []);
});

test("an environment value under a full root warns to declare a shared one", async () => {
  const text = /Environment value "e" merges as heard, in no order: under a full root, declare a shared value/;
  const values = "e: environment.Flag()", raise = 'a.registerEvent("x", v.e.raise());';
  assert.match((await build(values, raise, 'root: "full"')).warnings.join("\n"), text);
  assert.doesNotMatch((await build(values, raise, 'root: "partial"')).warnings.join("\n"), text);
  assert.deepEqual((await build(hp, "", 'root: "full"')).warnings, []);
});

test("an invariant does not read one yet", async () => {
  const text = /An invariant cannot read shared value "hp"/;
  await refused(hp, "", text, 'invariants: [invariant("alive", game => game.root.every(({ state }) => state.hp > 0))]');
  await refused(hp, 'const alive = (game: any) => game["root"].every((item: any) => item.state["hp"] > 0);', text, 'invariants: [invariant("alive", alive)]');
  await refused(hp, "", /An invariant reads number and device id fields/, 'invariants: [invariant("alive", highest(v.hp as never).atLeast(1))]');
  // Another class's field of the same name is read.
  const { errors } = await build(hp, 'export const b = new DeviceClass("b", { state: object({ hp: local.number({ min: 0, max: 9 }, 0) }) });',
    'classes: [root, a, b], invariants: [invariant("b", game => game.b.every(({ state }) => state.hp < 10))]');
  assert.deepEqual(errors, []);
});

test("a class's adapter shows one, by its name", async () => {
  const show = (name: string) => `import { defineAdapter } from ${JSON.stringify(authoring)};
import type { a } from "./game.js";
defineAdapter<typeof a>(game => ({ input: () => undefined, render: () => "" + ${name} }));`;
  const of = (cls: string) => `adapters: { ${cls}: { generic: "./view.ts" } }`;
  assert.deepEqual((await build(hp, "", of("a"), show("game.global.hp.get()"))).errors, []);
  await refused(hp, "", /The game has no shared value "ph"/, of("a"), show("game.global.ph.get()"));
  assert.deepEqual((await build(hp, "", of("root"), show("(({ global: { hp } }) => hp.get())(game)"))).errors, []);
});
