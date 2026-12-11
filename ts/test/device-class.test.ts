import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { readDeviceClasses } from "../analysis/device-class.js";
import { runGameDefinition } from "../analysis/game-build.js";
import { InvalidDefinition } from "../analysis/game-model.js";

const authoring = fileURLToPath(new URL("../../games/authoring.d.ts", import.meta.url));

async function lower(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-device-class-"));
  try {
    const file = join(dir, "game.mts");
    const imports = "defineGameParams, definePackage, deviceClass, literal, runtime, setup, event, random, type ReadableU32Field, type U32Field, Flag, GCounter, number";
    await writeFile(file, `import { ${imports} } from ${JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"))};\n${source}`);
    const program = ts.createProgram([file], {
      strict: true, module: ts.ModuleKind.NodeNext, target: ts.ScriptTarget.ES2022,
    });
    const errors = ts.getPreEmitDiagnostics(program);
    assert.deepEqual(errors.map(error => ts.flattenDiagnosticMessageText(error.messageText, "\n")), []);
    const classes = readDeviceClasses(await runGameDefinition(program, [authoring]), []);
    assert.ok(classes);
    return classes;
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

test("class lowering keeps setup codes, param slots and environment contributions distinct", async () => {
  const [player, root] = await lower(`
    const root = deviceClass({ name: "root", singleton: true, state: {
      global: { own: GCounter(2) },
      environment: { count: GCounter(setup.number()) },
    } });
    const player = deviceClass({
      name: "player",
      params: {
        health: setup.random.u32(1, 10),
        ready: setup.Flag(),
      },
      state: {
        local: { health: number(setup.number({ min: 0, max: 100 })) },
        global: { count: GCounter(1) },
      },
    });
    player.on("own", player.state.global.count.add(1));
    player.on("shared", root.state.environment.count.add(2));
    player.on("heal", player.state.local.health.set(player.params.health))
      .precondition(player.state.local.health.atLeast(player.params.health), player.state.local.health.set(0));
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player] });
  `);
  assert.deepEqual(player.classInfo, { name: "player", code: 1, singleton: false });
  assert.deepEqual(root.classInfo, { name: "root", code: 2, singleton: true });
  assert.deepEqual(player.fields.map(f => [f.section, f.name, f.fieldCode, f.scope, f.initializer]), [
    ["params", "health", 1, "local", { kind: "random", min: 1, max: 10 }],
    ["params", "ready", 2, "local", { kind: "bundle", key: 0xd69fe2e8, name: "ready" }],
    ["state", "health", 4, "local", { kind: "bundle", key: 0xd380a4b3, name: "health" }],
  ]);
  assert.deepEqual(player.targets[0], root.targets[0]);
  assert.deepEqual([player.targets[0].ownerClass, player.targets[0].fieldCode, player.targets[0].initializer],
    [2, 1, { kind: "bundle", key: 0x8535c9f8, name: "count" }]);
  assert.deepEqual([player.targets[1].ownerClass, player.targets[1].fieldCode], [1, 3]);
  assert.deepEqual(player.operations.slice(1).map(op => op.contribution), [{ code: 2, value: 1 }, { code: 1, value: 2 }]);
  assert.deepEqual(player.predicates.map(p => [p.code, p.valueField]), [[3, 1]]);
  assert.deepEqual(player.operations[0].apply, [{ code: 3, kind: "set", value: 0, valueField: 1 }]);
});

test("lowering assigns fixed payload positions to recorded scalar and list inputs", async () => {
  const [game] = await lower(`
    const player = deviceClass({ name: "player", state: { local: { points: number() } } });
    const values = player.input("visit", {
      roll: random.u32(1, 6), peers: event.list(2, event.u32(0, 1)), limit: event.u32(2, 8),
    });
    player.on(values, player.state.local.points.add(values.roll))
      .precondition(player.state.local.points.atLeast(values.limit), player.state.local.points.set(values.peers.at(1)));
    export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
  `);
  assert.deepEqual(game.operations[0].captures, [
    { name: "limit", code: 1, min: 2, max: 8, count: 1, payloadWord: 1 },
    { name: "peers", code: 2, min: 0, max: 1, count: 2, payloadWord: 2 },
    { name: "roll", code: 3, min: 1, max: 6, count: 1 },
  ]);
  assert.deepEqual(game.predicates.map(p => [p.capture, p.element]), [[1, 0]]);
  assert.deepEqual(game.operations[0].apply, [{ code: 1, kind: "add", value: 0, capture: 3, element: 0 }]);
  assert.deepEqual(game.operations[0].reconcile, [{ code: 1, kind: "set", value: 0, capture: 2, element: 1 }]);
  assert.equal(game.operations[0].contribution, undefined);
});

test("a param the build fixes is a number anywhere, and a field may start from a setup value under its own name", async () => {
  const [player] = await lower(`
    const capacity = literal.number(6);
    const player = deviceClass({
      name: "player",
      params: { capacity, wait: setup.number({ min: 0, max: 9 }, { values: { slow: 9 } }) },
      state: { local: { load: number({ min: 0, max: capacity }, 0), level: number(setup.number({ min: 2, max: 5 })) } },
    });
    player.on("load", player.state.local.load.set(player.params.capacity))
      .precondition(player.state.local.load.atMost(player.params.wait));
    export default definePackage({ root: "full", classes: [player] });
  `);
  assert.deepEqual(player.literals, [{ name: "capacity", value: 6 }]);
  assert.deepEqual(player.fields.map(item => [item.section, item.name, item.min, item.max, item.initializer!.kind]),
    [["params", "wait", 0, 9, "bundle"], ["state", "level", 2, 5, "bundle"], ["state", "load", 0, 6, "literal"]]);
  assert.deepEqual(player.operations[0].apply, [{ code: 3, kind: "set", value: 6 }]);
  assert.deepEqual(player.package!.keys.map(item => [item.name, item.min, item.max]).sort(), [["level", 2, 5], ["wait", 0, 9]]);
});

test("a runtime param is set by the organizer's event on the root and a reaction in each other class", async () => {
  const games = await lower(`
    const game = defineGameParams({ hit: runtime.number({ min: 1, max: 1000 }, 50), open: runtime.Flag(true) });
    const boss = deviceClass({ name: "boss", singleton: true, state: { local: { hp: number(0) } } });
    const altar = deviceClass({ name: "altar", params: { rest: runtime.number({ min: 0, max: 9 }, 3) }, state: { local: { hits: number(0) } } });
    const card = deviceClass({ name: "card", guest: true });
    altar.onEnter(card, () => altar.state.local.hits.add(1));
    altar.on("hit", altar.state.local.hits.add(game.params.hit)).precondition(altar.state.local.hits.atMost(altar.params.rest));
    boss.on("revive", boss.state.local.hp.set(game.params.hit));
    export default definePackage({ root: "full", classes: [boss, altar, card] });
  `);
  const [boss, altar, card] = ["boss", "altar", "card"].map(name => games.find(game => game.classInfo?.name === name)!);
  assert.deepEqual(altar.package!.timelineEvents!.map(item => [item.name, item.code, item.data[0].min, item.data[0].max]),
    [["param altar.rest", 1, 0, 9], ["param hit", 2, 1, 1000], ["param open", 3, 0, 1]]);
  const params = altar.fields.filter(item => item.section === "params").map(item => [item.name, item.value]);
  assert.deepEqual(params, [["hit", 50], ["open", 1], ["rest", 3]]);
  assert.deepEqual(altar.reactions!.map(item => [item.timelineEvent, item.apply[0].code, item.apply[0].kind]),
    [[2, 1, "set"], [3, 2, "set"], [1, 3, "set"]]);
  assert.deepEqual(boss.operations.filter(item => item.param).map(item => [item.param, item.apply.map(action => action.kind)]), [
    [{ name: "hit", value: 50, timelineEvent: 2 }, ["set", "push"]],
    [{ name: "open", value: 1, timelineEvent: 3 }, ["set", "push"]],
    [{ name: "altar.rest", value: 3, timelineEvent: 1 }, ["push"]],
  ]);
  assert.deepEqual([card.fields, card.reactions], [[], undefined]);

  // It is no number the build knows, so no limit of a field.
  await assert.rejects(lower(`const max = runtime.number({ min: 0, max: 9 }, 1);
    export default deviceClass({ name: "root", singleton: true, params: { max }, state: { local: { n: number({ min: 0, max }) } } });`),
  /'min' does not exist/);
});

test("frontend rejects unsupported initializers and cross-owner writes with source diagnostics", async () => {
  const invalidCases = [
    [`export default deviceClass({
      name: "player",
      state: { environment: { count: GCounter() } }
    });`, /in the singleton class/],
    [`export default deviceClass({
      name: "root", singleton: true,
      params: { flag: Flag() as never }, state: {}
    });`, /A param is setup.number/],
    [`export default deviceClass({ name: "player", params: { n: runtime.number({ min: 0, max: 9 }, 5) } });`,
      /A game with runtime params has a singleton class/],
    [`const root = deviceClass({ name: "root", singleton: true, params: { n: runtime.number({ min: 0, max: 9 }, 10) } });
      export default definePackage({ root: "full", classes: [root] });`, /value at the start must be a literal integer from 0 through 9/],
    [`const root = deviceClass({ name: "root", singleton: true });
      const card = deviceClass({ name: "card", guest: true, params: { n: runtime.number({ min: 0, max: 9 }, 1) } });
      const host = deviceClass({ name: "host", state: { local: { seen: number() } } });
      host.onEnter(card, () => host.state.local.seen.add(1));
      export default definePackage({ root: "full", classes: [root, host, card] });`, /a card hears no change/],
    [`export default deviceClass({ name: "player", params: { n: literal.number(1.5) } });`, /literal.number takes a whole number/],
    [`export default deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 5 }, setup.number({ min: 0, max: 9 })) } } });`,
      /A field's setup value lies within its own range, 0 through 5/],
    [`export default deviceClass({
      name: "player",
      state: { local: { health: number({ min: 0, max: 10 }, setup.random.u32(0, 11)) } }
    });`, /setup random maximum/],
    [`const root = deviceClass({ name: "root", singleton: true, state: { global: { count: GCounter() } } });
      const player = deviceClass({ name: "player", state: {} });
      player.on("contribute", root.state.global.count.add(1));
      export default definePackage({ root: "full", classes: [root, player] });`, /Only environment fields/],
    [`const player = deviceClass({
      name: "player",
      state: { local: { hits: number() }, global: { count: GCounter() } }
    });
    const hit = player.state.local.hits.add(1);
    const forgedScalar = player.state.global.count as unknown as ReadableU32Field;
    player.on("hit", hit).precondition(forgedScalar.atLeast(1), hit);
    export default definePackage({ root: "full", classes: [player] });`, /Tentative event dependencies currently require scalar fields/],
    [`const player = deviceClass({
      name: "player",
      params: { limit: setup.number() }, state: {}
    });
    const forgedMutable = player.params.limit as unknown as U32Field;
    player.on("rewrite", forgedMutable.set(2)).precondition(player.params.limit.atLeast(0), forgedMutable.set(0));
    export default definePackage({ root: "full", classes: [player] });`, /Update a number field in this device class's state/],
    [`const player = deviceClass({ name: "player", state: { local: { points: number() } } });
      const first = player.input("visit", { limit: event.u32(2, 8) });
      const second = player.input("other", { limit: event.u32(2, 8) });
      player.on(second, player.state.local.points.add(second.limit));
      const action = player.state.local.points.add(1);
      player.on(first, action).precondition(player.state.local.points.atLeast(second.limit), action);
      export default definePackage({ root: "full", classes: [player] });`, /The operand must be a value of this event/],
  ] as const;
  for (const [source, expected] of invalidCases) {
    await assert.rejects(lower(source), error => {
      assert.ok(error instanceof InvalidDefinition, String((error as Error).stack));
      assert.match(error.message, expected);
      assert.ok(error.node.getStart() >= 0);
      return true;
    });
  }
});

// The library a definition runs against implements every value authoring.d.ts declares (docs/compiler.md).
test("the authoring library implements every value of authoring.d.ts", async () => {
  const { createAuthoring } = await import("../analysis/authoring.js");
  const { api } = createAuthoring();
  const file = ts.createSourceFile(authoring, await readFile(authoring, "utf8"), ts.ScriptTarget.ES2022, true);
  const missing: string[] = [];
  const exported = (node: ts.Node) => ts.getCombinedModifierFlags(node as ts.Declaration) & ts.ModifierFlags.Export;
  const check = (statements: readonly ts.Statement[], owner: Record<string, unknown> | undefined, prefix: string, all: boolean) => {
    for (const statement of statements) {
      if (!all && !exported(statement)) continue;
      const names = ts.isVariableStatement(statement) ? statement.declarationList.declarations.map(item => item.name.getText(file))
        : (ts.isFunctionDeclaration(statement) || ts.isClassDeclaration(statement) || ts.isModuleDeclaration(statement)) && statement.name
          ? [statement.name.getText(file)] : [];
      for (const name of names) {
        const value = owner?.[name];
        if (value === undefined) missing.push(prefix + name);
        if (ts.isModuleDeclaration(statement) && statement.body && ts.isModuleBlock(statement.body)) {
          check(statement.body.statements, value as Record<string, unknown> | undefined, `${prefix}${name}.`, true);
        }
      }
    }
  };
  check(file.statements, api, "", false);
  // A device class's members too: the encounters, its ranges and its id among them.
  const declared = file.statements.find((item): item is ts.InterfaceDeclaration => ts.isInterfaceDeclaration(item) && item.name.text === "DeviceClass")!;
  const instance = (api.deviceClass as (definition: unknown) => object)({ name: "probe" });
  for (const member of declared.members) {
    if (member.name && ts.isIdentifier(member.name) && !(member.name.text in instance)) missing.push(`DeviceClass.${member.name.text}`);
  }
  assert.deepEqual(missing, []);
});
