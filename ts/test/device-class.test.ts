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
    const imports = "definePackage, DeviceClass, object, local, neighborhood, global, environment, setup, event, random, type ReadableU32Field, type U32Field";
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

test("class lowering keeps setup codes, info slots and environment contributions distinct", async () => {
  const [player, root] = await lower(`
    const root = new DeviceClass("root", { state: object({
      count: environment.GCounter(setup.fromBundle("initialCount")),
      own: global.GCounter(2),
    }) }, { singleton: true });
    const player = new DeviceClass("player", {
      info: object({
        health: neighborhood.number({ min: 1, max: 10 }, setup.random.u32(1, 10)),
        ready: global.Flag(true),
      }),
      state: object({
        health: local.number({ min: 0, max: 100 }, setup.fromBundle("health")),
        count: global.GCounter(1),
      }),
    });
    player.registerEvent("own", player.state.count.add(1));
    player.registerEvent("shared", root.state.count.add(2));
    player.registerEvent("heal", player.state.health.atLeast(player.info.health),
      player.state.health.set(player.info.health), player.state.health.set(0));
    export default definePackage({ root: "full", classes: [root, player] });
  `);
  assert.deepEqual(player.classInfo, { name: "player", code: 1, singleton: false });
  assert.deepEqual(root.classInfo, { name: "root", code: 2, singleton: true });
  assert.deepEqual(player.fields.map(f => [f.section, f.name, f.fieldCode, f.scope, f.initializer]), [
    ["info", "health", 1, "neighborhood", { kind: "random", min: 1, max: 10 }],
    ["info", "ready", 2, "global", { kind: "literal", value: 1 }],
    ["state", "health", 4, "local", { kind: "bundle", key: 0xd380a4b3, name: "health" }],
  ]);
  assert.deepEqual(player.targets[0], root.targets[0]);
  assert.deepEqual([player.targets[0].ownerClass, player.targets[0].fieldCode, player.targets[0].initializer],
    [2, 1, { kind: "bundle", key: 0xeaaae056, name: "initialCount" }]);
  assert.deepEqual([player.targets[1].ownerClass, player.targets[1].fieldCode], [1, 3]);
  assert.deepEqual(player.operations.slice(1).map(op => op.contribution), [{ code: 2, value: 1 }, { code: 1, value: 2 }]);
  assert.deepEqual(player.predicates.map(p => [p.code, p.valueField]), [[3, 1]]);
  assert.deepEqual(player.operations[0].apply, [{ code: 3, kind: "set", value: 0, valueField: 1 }]);
});

test("lowering assigns fixed payload positions to recorded scalar and list inputs", async () => {
  const [game] = await lower(`
    const player = new DeviceClass("player", { state: object({ points: local.number() }) });
    const values = event.capture({
      roll: random.u32(1, 6), peers: event.list(2, event.u32(0, 1)), limit: event.u32(2, 8),
    });
    player.registerEvent("visit", values, player.state.points.atLeast(values.limit),
      player.state.points.add(values.roll), player.state.points.set(values.peers.at(1)));
    export default definePackage({ root: "full", classes: [player] });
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

test("frontend rejects unsupported initializers and cross-owner writes with source diagnostics", async () => {
  const invalidCases = [
    [`export default new DeviceClass("player", {
      state: object({ count: environment.GCounter() })
    });`, /singleton device class state/],
    [`export default new DeviceClass("root", {
      info: object({ flag: environment.Flag() }), state: object({})
    }, { singleton: true });`, /singleton device class state/],
    [`export default new DeviceClass("player", {
      state: object({ health: local.number({ min: 0, max: 10 }, setup.random.u32(0, 11)) })
    });`, /setup random maximum/],
    [`const root = new DeviceClass("root", { state: object({ count: global.GCounter() }) }, { singleton: true });
      const player = new DeviceClass("player", { state: object({}) });
      player.registerEvent("contribute", root.state.count.add(1));
      export default definePackage({ root: "full", classes: [root, player] });`, /Only environment fields/],
    [`const player = new DeviceClass("player", {
      state: object({ hits: local.number(), count: global.GCounter() })
    });
    const hit = player.state.hits.add(1);
    const forgedScalar = player.state.count as unknown as ReadableU32Field;
    player.registerEvent("hit", forgedScalar.atLeast(1), hit, hit);
    export default definePackage({ root: "full", classes: [player] });`, /Tentative event dependencies currently require scalar fields/],
    [`const player = new DeviceClass("player", {
      info: object({ limit: local.number(10) }), state: object({})
    });
    const forgedMutable = player.info.limit as U32Field;
    player.registerEvent("rewrite", player.info.limit.atLeast(0), forgedMutable.set(2), forgedMutable.set(0));
    export default definePackage({ root: "full", classes: [player] });`, /Update a number field in this device class's state/],
    [`const player = new DeviceClass("player", { state: object({ points: local.number() }) });
      const first = event.capture({ limit: event.u32(2, 8) });
      const second = event.capture({ limit: event.u32(2, 8) });
      const action = player.state.points.add(1);
      player.registerEvent("visit", first, player.state.points.atLeast(second.limit), action, action);
      export default definePackage({ root: "full", classes: [player] });`, /capture binding registered on this event/],
  ] as const;
  for (const [source, expected] of invalidCases) {
    await assert.rejects(lower(source), error => {
      assert.ok(error instanceof InvalidDefinition);
      assert.match(error.message, expected);
      assert.ok(error.node.getStart() >= 0);
      return true;
    });
  }
});

// The library a definition runs against implements every value authoring.d.ts declares (tet/docs/game-build.md#running-the-definition).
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
  const deviceClass = file.statements.find((item): item is ts.ClassDeclaration => ts.isClassDeclaration(item) && item.name?.text === "DeviceClass")!;
  const construct = api.DeviceClass as new (name: string, schema: unknown) => object;
  const instance = new construct("probe", { state: (api.object as (codecs: unknown) => unknown)({}) });
  for (const member of deviceClass.members) {
    if (member.name && ts.isIdentifier(member.name) && !(member.name.text in instance)) missing.push(`DeviceClass.${member.name.text}`);
  }
  assert.deepEqual(missing, []);
});
