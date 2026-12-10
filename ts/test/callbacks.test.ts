import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { runInNewContext } from "node:vm";
import { build } from "esbuild";
import ts from "typescript";
import { applyRootVerification, verifyScopedPackage } from "../analysis/scoped-verification.js";
import { bundleCallbacks, unwrappedCallbacks } from "../analysis/callbacks.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import { buildGame, runGameDefinition } from "../analysis/game-build.js";
import { InvalidDefinition, type GameModel } from "../analysis/game-model.js";
import { partialGameSource, runtimeGameSource } from "../analysis/runtime-game.js";

// JS callbacks (tet/docs/callback-handlers.md): what the build refuses in a callback and the library code it bundles,
// and what the generated logic does with a callback's writes. bayou_js_tests' callbacks::run runs the callbacks example on
// mQuickJS.

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.d.ts");
const authoringImport = JSON.stringify(authoring.replace(/\.d\.ts$/, ".js"));

/** A partial-root game of one player class with `body`, and other project files. */
function project(body: string): string {
  return `import { definePackage, DeviceClass, run, object, local, event, sequence, all, type CallbackOf } from ${authoringImport};
export const player = new DeviceClass("player", { state: object({
  gold: local.number({ min: 0, max: 50 }, 10),
  badge: local.Flag(),
  score: local.GCounter(),
  log: local.ring(4, { max: 100 }),
}) });
${body}
export default definePackage({ classes: [player], root: "partial" });
`;
}

/** The game's classes with their callbacks bundled, or the build's messages as `file:line: message`. */
async function compile(game: string, files: Record<string, string> = {}): Promise<{ games?: GameModel[]; errors: string[] }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-callbacks-"));
  try {
    await writeFile(join(dir, "game.ts"), game);
    for (const [name, text] of Object.entries(files)) await writeFile(join(dir, name), text);
    const program = ts.createProgram([join(dir, "game.ts")], { strict: true, noEmit: true, target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.NodeNext, skipLibCheck: true });
    const where = (item: ts.Diagnostic) => {
      const at = item.file && item.start !== undefined ? item.file.getLineAndCharacterOfPosition(item.start) : undefined;
      return `${item.file ? item.file.fileName.slice(dir.length + 1) : ""}:${at ? at.line + 1 : 0}: ${
        ts.flattenDiagnosticMessageText(item.messageText, "\n")}`;
    };
    const types = ts.getPreEmitDiagnostics(program);
    if (types.length) return { errors: [...unwrappedCallbacks(program, [authoring]), ...types].map(where) };
    const diagnostics: ts.Diagnostic[] = [];
    let games: GameModel[] | undefined;
    try {
      games = readDeviceClasses(await runGameDefinition(program, [authoring]), diagnostics);
    } catch (error) {
      if (!(error instanceof InvalidDefinition)) throw error;
      const at = error.node.getSourceFile().getLineAndCharacterOfPosition(error.node.getStart());
      return { errors: [`${error.node.getSourceFile().fileName.slice(dir.length + 1)}:${at.line + 1}: ${error.message}`] };
    }
    diagnostics.push(...await bundleCallbacks(games!, program, [authoring], build));
    return { games, errors: diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error).map(where) };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

/** Builds `callback` as event "e"'s action and returns the build's errors. */
async function refused(callback: string, files: Record<string, string> = {}, before = ""): Promise<string[]> {
  return refusedAction(`run(${callback})`, files, before);
}

/** As `refused`, of any action. */
async function refusedAction(action: string, files: Record<string, string> = {}, before = ""): Promise<string[]> {
  return (await compile(project(`${before}\nplayer.registerEvent("e", ${action});`), files)).errors;
}

test("a callback may not use what differs between devices, in its own code or in library code", async () => {
  assert.match((await refused("({ local }) => { local.gold = Date.now(); }")).join(), /game\.ts:\d+: .*global "Date"/);
  assert.match((await refused("({ local }) => { local.gold = Math.random(); }")).join(), /Math\.random/);
  assert.match((await refused(`({ local }) => { local.gold = (Math as any)["ran" + "dom"](); }`)).join(), /reads Math only by name/);
  assert.match((await refused("({ local }) => { local.gold = (globalThis as any).x; }")).join(), /global "globalThis"/);
  // Library code is checked after bundling, and the error points into the library.
  const roll = { "dice.ts": "export function roll(): number {\n  return Math.floor(Math.random() * 6);\n}\n" };
  assert.match((await refused("({ local }) => { local.gold = roll(); }", roll, `import { roll } from "./dice.js";`)).join(),
    /dice\.ts:2: A JS callback cannot use Math\.random/);
});

test("a callback may not keep state between calls in the written forms; an alias passes", async () => {
  assert.match((await refused("({ local }) => { calls++; local.gold = calls; }", {}, "let calls = 0;")).join(), /changes top-level "calls"/);
  assert.match((await refused("({ local }) => { total = local.gold; }", {}, "let total = 0;")).join(), /assigns to top-level "total"/);
  const memory = { "memory.ts": "const seen: number[] = [];\nexport function remember(x: number): number {\n  seen.push(x);\n  return seen.length;\n}\n" };
  assert.match((await refused("({ local }) => { local.gold = remember(local.gold); }", memory, `import { remember } from "./memory.js";`)).join(),
    /memory\.ts:3: A JS callback changes top-level "seen" with push\(\)/);
  assert.match((await refused("({ local }) => { cache.n = local.gold; }", {}, "const cache = { n: 0 };")).join(), /assigns to top-level "cache"/);
  // Optimistic: a write through an alias is the author's to avoid.
  assert.deepEqual(await refused("({ local }) => { const alias = cache; alias.n = local.gold; }", {}, "const cache = { n: 0 };"), []);
  // Reads of top-level constants and helpers are fine, and they are bundled with the callback.
  const { games, errors } = await compile(project(`const STEP = 3;\nconst bump = (x: number) => x + STEP;\n` +
    `player.registerEvent("e", run(({ local }) => { local.gold = bump(local.gold); }));`));
  assert.deepEqual(errors, []);
  assert.match(games![0].callbackCode!, /var STEP = 3;[\s\S]*__tetRegister\(/);
});

test("a callback may not use the game definition's values", async () => {
  assert.match((await refused("({ local }) => { local.gold = player.state.gold as any; }")).join(), /"player": it is a game-definition value/);
});

test("a callback takes the enclosing function's values it was made with", async () => {
  const { games, errors } = await compile(project(`import { shared } from "./make.js";
const bonus = 1;
const scale = (x: number) => x * bonus;
function make(step: number, opts: { list: number[]; name?: string }): CallbackOf<typeof player> {
  const bonus = 100;
  return ({ local }) => { local.gold += scale(step) + opts.list[1]; if (bonus !== 100) local.gold = 0; };
}
function declared(step: number) {
  player.registerEvent("hoisted", run(inner));
  function inner({ local }: any) { local.gold += step; }
}
declared(7);
player.registerEvent("two", run(make(2, { list: [0, 1] })));
player.registerEvent("three", run(make(3, { list: [0, 2] })));
for (const by of [4, 5]) player.registerEvent(\`by\${by}\`, run(({ local }) => local.gold >= by), run(({ local }) => { local.gold = by; }));
player.registerEvent("shared", run(shared(6)));
const nested = (a: number) => (b: number) => ({ local }: any) => { local.gold = a * b; };
player.registerEvent("nested", run(nested(6)(7)));`), { "make.ts": "export const shared = (by: number) => ({ local }: any) => { local.gold = by; };\n" });
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  for (const [event, gold] of [["two", 13], ["three", 18], ["hoisted", 25], ["by4", 4], ["shared", 6], ["nested", 42], ["by5", 5]] as const) {
    assert.ok(player.event(event), event);
    assert.equal(player.field("gold"), gold, event);
  }
});

test("an enclosing value must be plain data a callback does not change, and errors still point at the source", async () => {
  const made = async (body: string, args: string) => (await refused(`make(${args})`, {}, `function make(x: any): (parts: any) => void { ${body} }`)).join();
  for (const value of ["player", "player.state.gold", "() => 1", "new Map()", "{ f: player }", "(() => { const loop: any = []; loop.push(loop); return loop; })()"]) {
    assert.match(await made("return ({ local }) => { local.gold = x; };", value), value.includes("player")
      ? /cannot use "x": it exists only in the build/ : /cannot use "x", a local of an enclosing function: only plain data/, value);
  }
  assert.match(await made("let n = 0; return ({ local }) => { n++; local.gold = n + x; };", "1"), /changes top-level "n"/);
  assert.match(await made("return ({ local }) => { x.n = 1; };", "{ n: 0 }"), /assigns to top-level "x"/);
  assert.match(await made("const f = ({ local }: any) => { local.gold = later; }; return f; let later = 1;", "1"), /cannot be read|Unreachable/);
  // A call after a rewritten callback on the same line keeps its place in the source.
  const { games, errors } = await compile(project(`const twice = (x: number) => ({ local }: any) => { local.gold = x; };
for (const x of [1]) { player.registerEvent("a", run(twice(x))); [2].forEach(y => twice(y)); player.registerEvent("b", run(({ local }) => { local.gold = x; })); player.registerEvent("c", player.state.gold.add(1)); }`));
  assert.deepEqual(errors, []);
  assert.match(games![0].operations.find(item => item.name === "c")!.sourceNode!.getText(), /^player\.registerEvent\("c", player\.state\.gold\.add\(1\)\)$/);
});

/** The partial-root logic of `game`'s player run in a vm against a model of the native side. */
function run(game: GameModel, rootClass = false) {
  const fields = game.fields.map(field => field.value);
  const containers = (game.containers ?? []).map(() => [] as number[]);
  const lvars = game.targets.map(() => 0);
  const contributions: [string, number][] = [];
  let captures: Record<number, number> = {};
  let handler: (event: number, phase: number) => boolean = () => false;
  let mutable = false;
  const read = (index: number, op?: number, at?: number) => {
    if (op === undefined) return fields[index];
    const list = containers[index];
    return op === 0 ? list.length : op === 1 ? list[at!] : op === 2 ? list[list.length - 1] : list.includes(at!);
  };
  const now = (what: number) => what & 2 ? lvars[what >> 3] : fields[what >> 3];
  // What the runtime does for a callback (js_game.hpp `callback_load`, `callback_store`); partial_js_tests has the real one.
  let table: string[][] = [];
  const linesOf = (kind: string) => table.filter(line => line[0] === kind).map(line => line.slice(1));
  const members = () => linesOf("m").map(([part, ...list]) => ({ part,
    list: list.flatMap((name, i) => i % 2 ? [] : [[name, Number(list[i + 1])] as const]) }));
  let given: any[] = [];
  const word = (value: any, min = -Infinity, max = Infinity) => {
    if (typeof value !== "number" || value !== value) throw Error("a callback's call takes a number");
    return Math.floor(Math.min(Math.max(value, min), max));
  };
  const methods = (index: number, mode: number) => {
    const write = (...args: [number, number, number?]) => {
      if (mode & 2) throw Error("a container cannot be written here by a callback");
      native.set(index, args[0], args[1], args[2]);
    };
    return { size: () => read(index, 0), at: (i: number) => read(index, 1, i), last: () => read(index, 2), has: (v: number) => read(index, 3, v),
      ...game.containers![index].kind === "array" ? { set: (i: number, v: number) => write(v, 3, i) } : {
        append: (v: number) => write(v, 0), pop: () => write(0, 1), clear: () => write(0, 2) } };
  };
  const apiOf = (mode: number, list: string[]) => {
    const effects: { kind: string; name: string; code: number; data: string[][] }[] = [];
    for (let i = 0; i + 4 < list.length;) {
      const count = Number(list[i + 4]);
      effects.push({ kind: list[i], name: list[i + 1], code: Number(list[i + 2]),
        data: Array.from({ length: count }, (_, k) => list.slice(i + 5 + k * 5, i + 10 + k * 5)) });
      i += 5 + count * 5;
    }
    const find = (kind: string, name: string) => {
      const found = effects.find(item => item.kind === kind && item.name === name);
      if (!found) throw Error(`no ${kind} of ${name} here`);
      return found;
    };
    const shared = (name: string, kind: string, writes: boolean) => {
      const words = linesOf("s").flat();
      for (let i = 0; i < words.length; i += 3) {
        const target = Number(words[i + 1]);
        if (words[i] !== name || (kind && game.targets[target].kind !== kind)) continue;
        if (writes ? words[i + 2] === "0" || mode & 6 : !(mode & 8)) throw Error(`${name} cannot be ${writes ? "written" : "read"} here by a callback`);
        return target;
      }
      throw Error(`no ${kind || "shared field"} ${name}`);
    };
    let pushed = false;
    return {
      send: (name: string) => { find("send", name); },
      push: (name: string, v: any) => {
        const { data } = find("push", name);
        if (Object.keys(v ?? {}).length !== data.length) throw Error("the data has the wrong names");
        for (const [item, min, max] of data) word(v[item], Number(min), Number(max));
        if (pushed) throw Error("at most one push an event");
        pushed = true;
      },
      start: (name: string) => { find("start", name); },
      schedule: (name: string, ms: number) => native.set(find("schedule", name).code, (native.eventTime?.() ?? 0) + word(ms, 1000)),
      cancel: (name: string) => native.set(find("schedule", name).code, 0),
      raise: (name: string) => native.contribute(shared(name, "flag", true), 0, 1),
      max: (name: string, v: number) => {
        const target = shared(name, "max", true);
        native.contribute(target, 0, word(v, game.targets[target].min, game.targets[target].max));
      },
      add: (name: string, a: number, b?: number) => native.contribute(shared(name, b === undefined ? "counter" : "keyed", true), b === undefined ? 0 : a, word(b ?? a)),
      read: (name: string) => lvars[shared(name, "", false)],
    };
  };
  const native: Record<string, any> = {
    load(mode: number, callback: number) {
      const [parts, effects, ...list] = linesOf("c")[callback];
      const argument: any = {};
      given = [];
      for (const part of parts.split(",").filter(Boolean)) argument[part] = {};
      for (const { part, list } of members()) for (const [name, what] of argument[part] ? list : []) {
        argument[part][name] = what & 4 ? methods(what >> 3, mode) : what & 1 ? now(what) !== 0 : now(what);
        if (what & 4) given.push(argument[part][name]);
      }
      for (let i = 0; i < list.length; i += 4) {
        const path = list[i].split("."), last = path.pop()!;
        const value = captures[Number(list[i + 1])];
        path.reduce((to, name) => to[name] ??= {}, argument)[last] = list[i + 3] === "1" || list[i + 2] !== "1"
          ? Array.from({ length: Number(list[i + 2]) }, () => value) : value;
      }
      if (effects !== "-") argument.api = apiOf(mode, linesOf("e")[Number(effects)]);
      return argument;
    },
    store(argument: any, mode: number, callback: number) {
      const parts = linesOf("c")[callback][0].split(",");
      for (const { part, list } of members()) if (parts.includes(part)) {
        for (const [name, what] of list) write(argument[part], name, what, mode);
        const keys = Object.keys(argument[part]);
        if (keys.length !== list.length) throw Error(`${part} has other fields than the class: ${keys.join(", ")}`);
      }
    },
    install(callback: typeof handler, text?: string) { handler = callback; table = (text ?? "").split("\n").map(line => line.split("\t")); },
    read,
    capture: (code: number) => captures[code],
    set(index: number, value: number, op?: number, at?: number) {
      if (!mutable) throw Error("field mutation outside action");
      if (op === undefined) fields[index] = value;
      else if (op === 0) containers[index].push(value);
      else if (op === 1) containers[index].pop();
      else if (op === 2) containers[index].length = 0;
      else containers[index][at!] = value;
    },
    lvar: (target: number) => lvars[target],
    contribute(target: number, _slot: number, value: number) {
      if (!mutable) throw Error("contribution outside action");
      contributions.push([game.targets[target].name, value]);
      lvars[target] = game.targets[target].kind === "flag" ? 1 : lvars[target] + value;
    },
  };
  const write = (object: any, name: string, what: number, mode: number) => {
    const fixed = () => { throw Error(`${name} cannot be written here by a callback`); };
    if (what & 4) { if (object[name] !== given.shift()) fixed(); return; }
    const next = what & 1 ? Number(!!object[name]) : object[name];
    if (next === now(what)) return;
    const field = game.fields[what >> 3];
    if (mode & 2 || (what & 2 ? mode & 4 : field.section === "info" || (mode & 1 && field.scope === "global"))) fixed();
    if (what & 1 && !next) throw Error("a Flag only raises");
    if (typeof next !== "number" || next !== next) throw Error(`${name} takes a number`);
    if (what & 2) {
      if (next < now(what)) throw Error("a GCounter only grows");
      native.contribute(what >> 3, 0, Math.floor(next - now(what)));
    } else native.set(what >> 3, Math.floor(Math.min(Math.max(next, field.min ?? 0), field.max ?? 0xffffffff)));
  };
  const api = new Proxy(native, { get: (target, name) => target[name as string] ?? (() => {}) });
  runInNewContext(partialGameSource(game, [], rootClass, rootClass), { __mjaculusModules: { "tet-bayou": api } });
  const code = (name: string) => game.operations.findIndex(operation => (operation.key ?? operation.name) === name) + 1;
  return {
    fields, containers, lvars, contributions,
    /** Handler entry `entry`'s action, as the runtime calls a transaction's rule. */
    entry(entry: number): boolean {
      mutable = true;
      try { return handler(entry, 1); } finally { mutable = false; }
    },
    field: (name: string) => fields[game.fields.findIndex(field => field.name === name)],
    /** Event `name` with captures by code: its guard, then, when it holds, its action. */
    event(name: string, values: Record<number, number> = {}): boolean {
      captures = values;
      mutable = false;
      if (!handler(code(name), 0)) return false;
      mutable = true;
      try { return handler(code(name), 1); } finally { mutable = false; }
    },
  };
}

test("a callback's writes keep each field's kind: numbers clamp, a Flag only raises, a GCounter takes the difference", async () => {
  const { games, errors } = await compile(project(`
const play = event.capture({ points: event.u32(0, 100) });
player.registerEvent("play", play, run(({ local, inputs }) => {
  local.gold += inputs.points;
  local.score += inputs.points;
  local.score += 1;
  if (inputs.points > 5) local.badge = true;
  local.log.append(inputs.points);
}));
player.registerEvent("lower", run(({ local }) => { local.badge = false; }));
player.registerEvent("spend", run(({ local }) => local.gold >= 20), run(({ local }) => { local.gold -= 20; }));
player.registerEvent("peek", run(({ local }) => { local.gold = local.log.size() * 10 + local.log.last(); }));
player.registerEvent("both", all(player.state.gold.atLeast(45), run(({ local }) => local.log.size() >= 2)), run(({ local }) => {
  local.gold = 0;
  local.gold += 7;
}));`));
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  const points = games![0].operations.find(item => item.name === "play")!.captures!.find(item => item.name === "points")!.code;

  assert.ok(player.event("play", { [points]: 30 }));
  assert.equal(player.field("gold"), 40);
  assert.deepEqual(player.contributions, [["badge", 1], ["score", 31]]);
  assert.deepEqual(player.containers[0], [30]);
  // A number clamps to its declared maximum; a raised Flag is raised once.
  assert.ok(player.event("play", { [points]: 30 }));
  assert.equal(player.field("gold"), 50);
  assert.deepEqual(player.contributions.slice(2), [["score", 31]]);
  // A callback guard reads; its action writes.
  assert.ok(player.event("spend"));
  assert.equal(player.field("gold"), 30);
  // A DSL guard and a callback guard in one conjunction; a callback sees its own writes.
  assert.ok(!player.event("both"));
  assert.ok(player.event("peek"));
  assert.equal(player.field("gold"), 50);
  assert.ok(player.event("both"));
  assert.equal(player.field("gold"), 7);
  // Lowering a raised Flag throws, which the runtime makes the hard error Logic.
  assert.throws(() => player.event("lower"), /a Flag only raises/);
});

test("the logic gives a callback no Date, performance, globalThis or Math.random, beyond the build's check", () => {
  const game: GameModel = {
    fields: [{ name: "probe", value: 0, min: 0, max: 100, codecKind: "number", scope: "local", section: "state" }],
    targets: [], predicates: [],
    operations: [{ name: "probe", predicate: 0, apply: [{ code: 1, kind: "callback", value: 0 }], reconcile: [] }],
    callbacks: [{ node: ts.factory.createIdentifier("probe"), role: "action", parts: ["local"], captures: [], slot: 0 }], callbackCode:
      "__tetRegister(function (o) { o.local.probe = (typeof Date === 'undefined' ? 1 : 0) + (typeof performance === 'undefined' ? 2 : 0) +" +
      " (typeof globalThis === 'undefined' ? 4 : 0) + (Math.random === undefined ? 8 : 0) + (Math.floor(2.5) === 2 ? 16 : 0); });",
  };
  const player = run(game);
  assert.ok(player.event("probe"));
  assert.equal(player.field("probe"), 31);
});


test("a callback is checked as setting fields to unknown values: DSL proofs stand, a failure through it is unknown", async () => {
  const { games, errors } = await compile(project(`
player.registerEvent("pay", all(player.state.gold.atLeast(5)), run(({ local }) => { local.gold -= 5; }));
player.registerEvent("add", player.state.gold.add(1));
player.registerEvent("check", all(run(({ local }) => local.gold > 3)), player.state.badge.raise());`));
  assert.deepEqual(errors, []);
  const results = new Map((await verifyScopedPackage(games!, { timeoutMs: 2_000 })).classes[0].map(item => [item.operation, item]));
  // A DSL guard stays proven monotonic, beside an event whose callback may set its field to anything.
  assert.equal(results.get("pay")!.predicateMonotonicity.status, "proven");
  assert.equal(results.get("add")!.predicateMonotonicity.status, "proven");
  assert.equal(results.get("add")!.outputBounds?.status, "proven");
  // A callback guard is an unknown truth value: not proven, and never reported disproven.
  for (const key of ["predicateMonotonicity", "predicateAlwaysTrue", "predicateTrueForAllU32Inputs"] as const) {
    assert.equal(results.get("check")![key].status, "unknown", key);
    const result = results.get("check")![key];
    assert.match(result.status === "unknown" ? result.reason : "", /JS callback/);
  }
  for (const item of results.values()) {
    for (const [key, value] of Object.entries(item)) {
      if (value && typeof value === "object" && "status" in value) assert.notEqual(value.status, "disproven", `${item.operation} ${key}`);
    }
  }
});

test("a part of a callback's state is a plain object, written back after the call", async () => {
  const { games, errors } = await compile(project(`
player.registerEvent("memo", run(({ local }: any) => { local.memo = 1; }));
player.registerEvent("typo", run(({ local }: any) => { local.glod += 1; }));
player.registerEvent("swap", run(({ local }: any) => { local.log = []; }));
player.registerEvent("lose", run(({ local }: any) => { delete local.gold; }));
player.registerEvent("word", run(({ local }: any) => { local.gold = "9"; }));
player.registerEvent("over", run(({ local }) => { local.gold += 100; local.gold -= 90; }));
player.registerEvent("whole", run(({ local: mine }) => { const { gold } = mine; mine.gold = gold + 1.9; }));
player.registerEvent("failed", run(({ local }) => { local.gold = 1; throw new Error("stop"); }));`));
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  for (const event of ["memo", "typo"]) assert.throws(() => player.event(event), /local has other fields than the class: .*(memo|glod)/, event);
  assert.throws(() => player.event("swap"), /log cannot be written here/);
  for (const event of ["lose", "word"]) assert.throws(() => player.event(event), /gold takes a number/, event);
  assert.equal(player.field("gold"), 10);
  // A number clamps once, when the callback is done: 10 + 100 - 90.
  assert.ok(player.event("over"));
  assert.equal(player.field("gold"), 20);
  assert.ok(player.event("whole"));
  assert.equal(player.field("gold"), 21);
  // A callback that throws has written nothing.
  assert.throws(() => player.event("failed"), /stop/);
  assert.equal(player.field("gold"), 21);
});

test("a callback guard writes nothing, and every LVar a callback writes is the class's own", async () => {
  const { games, errors } = await compile(project(`
player.registerEvent("sneak", all(run(({ local }: any) => { local.gold = 1; return true; })), player.state.badge.raise());
player.registerEvent("sneakList", all(run(({ local }: any) => { local.log.append(1); return true; })), player.state.badge.raise());
player.registerEvent("second", run(({ local }) => { local.score += 2; }));`));
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  assert.throws(() => player.event("sneak"), /gold cannot be written here by a callback/);
  assert.throws(() => player.event("sneakList"), /a container cannot be written here by a callback/);
  // The GCounter after the Flag in the class's targets.
  assert.ok(player.event("second"));
  assert.deepEqual(player.contributions, [["score", 2]]);
});

test("the build's check refuses writes to globals and through constructors, and leaves a game's own add() alone", async () => {
  assert.match((await refused("({ local }) => { Object.assign(cache, { n: local.gold }); }", {}, "const cache = { n: 0 };")).join(),
    /changes \(Object\.assign\) top-level "cache"/);
  assert.match((await refused("({ local }) => { (Math as any).k = local.gold; }")).join(), /assigns to the global "Math"/);
  assert.match((await refused("({ local }) => { local.gold = (function () {}).constructor(\"return 1\")(); }")).join(), /constructor or prototype/);
  assert.match((await refused("() => { for (cache.k in { a: 1 }); }", {}, "const cache: Record<string, string> = {};")).join(),
    /assigns to top-level "cache"/);
  assert.match((await refused("({ local }) => { seen.add(local.gold); }", { "lib.ts": "export const seen = new Set<number>();" },
    'import { seen } from "./lib.js";')).join(), /with add\(\)/);
  assert.deepEqual(await refused("({ local }) => { local.gold = vec.add(local.gold, 1); }",
    { "lib.ts": "export const vec = { add(a: number, b: number) { return a + b; } };" }, 'import { vec } from "./lib.js";'), []);
});

test("a callback's inputs are typed from its event's captures", async () => {
  const { errors } = await compile(project(`
const order = event.capture({ item: event.u32(0, 9) });
player.registerEvent("buy", order, run(({ local, inputs }) => { local.gold = inputs.item + inputs.nope; }));`));
  assert.match(errors.join(), /Property 'nope' does not exist/);
});

test("a callback in a transaction's rules writes local fields only, as the DSL does", async () => {
  const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, global, event, neighbor, present, all,
  transaction } from ${authoringImport};
export const stall = new DeviceClass("stall", { state: object({ till: local.number({ min: 0, max: 100 }, 0) }) });
export const buyer = new DeviceClass("buyer", { state: object({
  coins: local.number({ min: 0, max: 100 }, 50),
  fame: global.number({ min: 0, max: 9 }, 0),
  thanks: local.number({ min: 0, max: 9 }, 0),
}) });
const stand = neighbor(stall, { range: "near" });
export const sale = transaction("sale", { initiator: buyer, responder: stall, onPart: "loss" });
sale.move(buyer.state.coins, stall.state.till, 10);
sale.onSettled(run(({ local }: any) => { local.thanks = 1; }));
sale.onFailed(run(({ global }: any) => { global.fame = 1; }));
buyer.registerEvent("buy", stand, all(present(stand)), sale.start(stand));
buyer.registerEvent("show", run(({ global }) => { global.fame = 2; }));
export default definePackage({ classes: [stall, buyer] });
`);
  assert.deepEqual(errors, []);
  const buyer = run(games!.find(item => item.classInfo?.name === "buyer")!);
  // Its events first (buy 1, show 2), then the initiator's onSettled (3) and onFailed (4).
  assert.ok(buyer.event("show"));
  assert.equal(buyer.field("fame"), 2);
  buyer.entry(3);
  assert.equal(buyer.field("thanks"), 1);
  assert.throws(() => buyer.entry(4), /fame cannot be written here by a callback/);
  // The refusal ends with the rule: an event writes the global field again.
  assert.ok(buyer.event("show"));
});

/** A game with every target of a callback's api; `body` adds its handlers. */
function apiProject(body: string, options = `root: "partial"`): string {
  return `import { definePackage, DeviceClass, run, object, local, event, neighbor, present, all, due, sequence, seconds, transaction,
  type CallbackApi } from ${authoringImport};
export const base = new DeviceClass("base", { state: object({ count: local.number({ min: 0, max: 9 }, 0) }) }, { singleton: true });
base.timelineEvent("won", { by: event.u32(0, 9) }, { once: true });
export const stall = new DeviceClass("stall", { state: object({ till: local.number({ min: 0, max: 9 }, 0) }) });
export const other = new DeviceClass("other", { state: object({ x: local.number({ min: 0, max: 9 }, 0) }) });
export const player = new DeviceClass("player", { state: object({ gold: local.number({ min: 0, max: 9 }, 5) }) });
const stand = neighbor(stall, { range: "near" }), peer = neighbor(other, { range: "near" });
export const sale = transaction("sale", { initiator: player, responder: stall, onPart: "loss", data: { tip: event.u32(0, 9) } });
sale.move(player.state.gold, stall.state.till, 1);
${body}
export default definePackage({ ${options}, classes: [base, other, player, stall] });
`;
}
const asks = `base.request("ask", event.capture({ n: event.u32(0, 9) }), base.state.count.set(1));\n`;
const apiErrors = async (body: string) => (await compile(apiProject(body))).errors.join("\n");

test("a callback's api is an ordinary object with what the DSL could do where the callback runs", async () => {
  const later = `player.registerEvent("later", due(), player.state.gold.add(1));\n`;
  const { games, errors } = await compile(apiProject(`${asks}${later}
const help = (a: CallbackApi, name: string) => { a.send(name, { n: 1 }); };
player.registerEvent("helper", run(({ api }) => { const mine = api; help(mine, "a" + "sk"); }));
player.registerEvent("plain", run(({ local }) => { local.gold = 1; }));
const all3 = ({ api }: any) => {};
player.registerEvent("met", stand, all(present(stand)), run(all3));
player.registerEvent("peer", peer, all(present(peer)), run(all3));
player.onLeave(stall.near, run(all3));
sale.onSettled(run(all3));
base.registerEvent("win", run(all3));`));
  assert.deepEqual(errors, []);
  const [base, , player] = games!;
  const effects = (game: GameModel, name: string) => {
    const operation = game.operations.find(item => (item.key ?? item.name) === name)!;
    return (game.callbacks![operation.apply[0].code - 1].effects ?? []).map(item => `${item.kind} ${item.name}`);
  };
  const due = ["schedule later", "cancel later"];
  assert.deepEqual(effects(player, "helper"), ["send ask", ...due]);
  assert.deepEqual(effects(player, "met"), ["send ask", "start sale", ...due]);
  // Only with the responder bound, and not when it leaves.
  assert.deepEqual(effects(player, "peer"), ["send ask", ...due]);
  assert.deepEqual(effects(player, "leave_stall"), ["send ask", ...due]);
  assert.deepEqual(effects(base, "win"), ["push won"]);
  const settled = player.transactions![0].settled!.apply[0];
  assert.deepEqual(player.callbacks![settled.code - 1].effects, []);
  // A callback that does not name the api records no game time.
  assert.deepEqual(effects(player, "plain"), []);
  const timed = (name: string) => !!player.operations.find(item => item.name === name)!.timed;
  assert.deepEqual([timed("helper"), timed("plain")], [true, false]);
});

/** A game whose callbacks read what the DSL reads. */
function readsProject(body: string): string {
  return `import { definePackage, DeviceClass, run, object, local, neighborhood, environment, physical, event, neighbor, present, all,
  observe, transaction, guards, match, any, sequence, type CallbackOf, type CallbackPredicateOf } from ${authoringImport};
export const base = new DeviceClass("base", { state: object({
  alarm: environment.Flag(), best: environment.Max({ min: 0, max: 50 }), total: environment.GCounter(),
  seen: local.number({ min: 0, max: 9 }, 0),
}) }, { singleton: true });
export const stall = new DeviceClass("stall", { state: object({
  open: neighborhood.number({ min: 0, max: 5 }, 1), warden: neighborhood.device(), till: local.number({ min: 0, max: 9 }, 0),
}) });
export const player = new DeviceClass("player", {
  physical: object({ lid: physical.Flag(), heat: physical.number({ min: 0, max: 100 }) }),
  state: object({ gold: local.number({ min: 0, max: 999 }, 0), carrying: neighborhood.number({ min: 0, max: 5 }, 0) }),
});
const stand = neighbor(stall, { range: "near" });
export const sale = transaction("sale", { initiator: player, responder: stall, onPart: "loss", data: { tip: event.u32(0, 9) } });
sale.move(player.state.gold, stall.state.till, 1);
${body}
export default definePackage({ root: "partial", classes: [base, player, stall] });
`;
}

test("a callback reads its neighbor, its physical state and neighborhood aggregates, recorded with its event", async () => {
  const { games, errors } = await compile(readsProject(`
player.registerEvent("look", stand, all(present(stand)), run(({ local, neighbor, physical }) => {
  local.gold = neighbor.state.open * 100 + physical.heat + (physical.lid ? 1 : 0) + (neighbor.state.warden === neighbor.id ? 2 : 0);
}));
player.registerEvent("still", stand, all(present(stand)), run(({ local }) => { local.gold = 1; }));
player.onLeave(stall.near, run(({ local, physical }) => { local.gold = physical.heat; }));
const near = event.capture({ most: observe.neighborhood.max(player.state.carrying), knew: observe.environment(base.state.total) });
player.registerEvent("sum", near, run(({ local, inputs }) => { local.gold = inputs.most + inputs.knew; }));
player.registerEvent("hot", run(({ physical }) => physical.heat > 50), player.state.gold.set(9));
sale.respond(run(({ local, inputs }) => local.till < inputs.tip), run(({ local, inputs }) => { local.till = inputs.tip; }));
sale.onSettled(run(({ local, inputs }) => { local.gold = inputs.tip; }));`));
  assert.deepEqual(errors, []);
  const game = games!.find(item => item.classInfo?.name === "player")!;
  const captures = (name: string) => Object.fromEntries((game.operations.find(item => (item.key ?? item.name) === name)!.captures ?? [])
    .map(item => [item.name, item.code]));
  assert.deepEqual(Object.keys(captures("look")).sort(), ["id", "physical.heat", "physical.lid", "state.open", "state.warden"]);
  // Unless it names `neighbor`, or when the neighbor left, nothing of the neighbor is recorded but its id.
  assert.deepEqual(Object.keys(captures("still")), ["id"]);
  assert.deepEqual(Object.keys(captures("leave_stall")).sort(), ["id", "physical.heat", "physical.lid"]);

  const player = run(game);
  const at = captures("look");
  assert.ok(player.event("look", { [at.id]: 7, [at["state.open"]]: 3, [at["state.warden"]]: 7, [at["physical.heat"]]: 40, [at["physical.lid"]]: 1 }));
  assert.equal(player.field("gold"), 343);
  const sum = captures("sum");
  assert.ok(player.event("sum", { [sum.most]: 2, [sum.knew]: 30 }));
  assert.equal(player.field("gold"), 32);
  const heat = captures("hot")["physical.heat"];
  assert.ok(!player.event("hot", { [heat]: 50 }));
  assert.ok(player.event("hot", { [heat]: 51 }));
});

test("a callback's api contributes to the shared fields and reads them only on the root", async () => {
  const { games, errors } = await compile(readsProject(`
base.timelineEvent("note", { n: event.u32(0, 9) });
player.registerEvent("give", run(({ api }) => { api.raise("alarm"); api.max("best", 80); api.add("total", 2.9); }));
player.registerEvent("direct", run(({ local }: any) => { local.total += 1; }));
player.registerEvent("peek", run(({ local, api }) => { local.gold = api.read("total"); }));
player.registerEvent("sneak", all(run(({ api }) => { (api as any).add("total", 1); return true; })), player.state.gold.set(1));
player.registerEvent("wrong", run(({ api }) => { api.add("alarm", 1); }));
base.registerEvent("count", run(({ local, api }) => api.read("total") >= 2), run(({ local, api }) => { local.seen = api.read("total"); }));`));
  assert.deepEqual(errors, []);
  const [base, game] = games!;
  const player = run(game);
  assert.ok(player.event("give"));
  assert.deepEqual(player.contributions, [["alarm", 1], ["best", 50], ["total", 2]]);
  assert.throws(() => player.event("direct"), /local has other fields than the class: .*total/);
  assert.throws(() => player.event("peek"), /total cannot be read here/);
  assert.throws(() => player.event("sneak"), /total cannot be written here/);
  assert.throws(() => player.event("wrong"), /no counter alarm/);
  assert.equal(player.contributions.length, 3);
  const root = run(base);
  assert.ok(!root.event("count"));
  root.lvars[base.targets.findIndex(item => item.name === "total")] = 4;
  assert.ok(root.event("count"));
  assert.equal(root.field("seen"), 4);
});

test("a callback's parts are typed by its handler", async () => {
  const bad = async (body: string) => (await compile(readsProject(body))).errors.join("\n");
  for (const [body, message] of [
    ['base.request("get", event.capture({ n: event.u32(0, 9) }), run(({ local, inputs }) => { local.seen = inputs.m; }));', /'m' does not exist/],
    ['player.onEnter(stall.near, run(({ local, neighbor }) => { local.gold = neighbor.state.till; }));', /'till' does not exist/],
    ['player.onLeave(stall.near, () => run(({ local, neighbor }) => { local.gold = neighbor.state.open; }));', /'state' does not exist/],
    ['player.registerEvent("hot", run(({ physical }) => physical.cold > 1), player.state.gold.set(9));', /'cold' does not exist/],
    ['const won = base.timelineEvent("won", { by: event.u32(0, 9) }); player.on(won, run(({ local, inputs }) => { local.gold = inputs.to; }));', /'to' does not exist/],
    ['player.registerEvent("x", all(run(({ local }) => local.silver > 1)), player.state.gold.set(9));', /'silver' does not exist/],
    ['sale.respond(run(() => true), run(({ local, inputs }) => { local.till = inputs.tap; }));', /'tap' does not exist/],
    ['sale.onFailed(run(({ local }) => { local.till = 1; }));', /'till' does not exist/],
    ['const f: CallbackOf<typeof player, typeof stand> = ({ local, neighbor }) => { local.gold = neighbor.state.shut; };', /'shut' does not exist/],
    ['player.registerEvent("x", run(({ local }) => { local.total = 1; }));', /'total' does not exist/],
  ] as const) assert.match(await bad(body), message, body);
});

test("a callback gets the parts it names, and must name them", async () => {
  // Anything but a list of names would hide what it takes.
  for (const callback of ["(parts: any) => { parts.local.gold = 1; }", "({ local, ...rest }: any) => { local.gold = 1; }",
    "function () { arguments[0].local.gold = 1; }", "(...all: any[]) => {}"]) {
    const errors = (await refused(callback)).join();
    assert.match(errors, callback.startsWith("function") ? /"arguments"/ : /names the parts it takes/, callback);
  }
  assert.match((await refused("({ loca }: any) => {}")).join(), /"loca" is none/);
  // A part the handler cannot give is refused where the types do not see it.
  assert.match((await refused("({ neighbor }: any) => {}")).join(), /binds no neighbor/);
  assert.match((await compile(readsProject("sale.onSettled(run(({ physical }: any) => {}));"))).errors.join(), /reads no physical state/);
  for (const part of ["neighbor", "inputs"]) {
    assert.match((await refused(`({ ${part} }) => {}`)).join(), new RegExp(`'${part}' does not exist`));
  }

  const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, neighborhood, global, event } from ${authoringImport};
export const player = new DeviceClass("player", {
  info: object({ strength: local.number({ min: 0, max: 9 }, 4) }),
  state: object({ gold: local.number({ min: 0, max: 9 }, 1), seen: neighborhood.number({ min: 0, max: 9 }, 2),
    fame: global.number({ min: 0, max: 9 }, 3), log: local.ring(4, { max: 9 }) }),
});
const captures = event.capture({ n: event.u32(0, 9), list: event.list(2, event.u32(0, 9)) });
player.registerEvent("move", captures, run(({ neighborhood, global, info, inputs: { n, list: [first] } }) => {
  neighborhood.seen = info.strength + n;
  global.fame = first;
}));
player.registerEvent("log", captures, run(({ local: { log }, inputs }) => { log.append(inputs.n); }));
player.registerEvent("scope", run(({ local }: any) => { local.fame = 1; }));
export default definePackage({ classes: [player] });
`);
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  const [n, list] = ["n", "list"].map(name => games![0].operations[0].captures!.find(item => item.name === name)!.code);
  assert.ok(player.event("move", { [n]: 5, [list]: 7, [list + 1]: 8 }));
  assert.deepEqual(["gold", "seen", "fame"].map(name => player.field(name)), [1, 9, 7]);
  assert.ok(player.event("log", { [n]: 5 }));
  assert.deepEqual(player.containers[0], [5]);
  // A field of a part it does not name.
  assert.throws(() => player.event("scope"), /local has other fields than the class: .*fame/);
});

test("the checker takes a callback to change only the state it names", async () => {
  const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, global, event, all } from ${authoringImport};
export const base = new DeviceClass("base", { state: object({
  round: local.number({ min: 0, max: 9 }, 0), level: local.number({ min: 0, max: 9 }, 0), score: global.number({ min: 0, max: 99 }, 0) }) }, { singleton: true });
export const player = new DeviceClass("player", { state: object({ gold: local.number({ min: 0, max: 9 }, 5) }) });
base.timelineEvent("won", { by: event.u32(0, 9) });
base.registerEvent("next", run(({ local }) => { local.round += 1; local.level += 1; }));
base.registerEvent("win", base.state.score.atMost(0), base.state.score.set(1));
const order = event.capture({ n: event.u32(0, 9) });
base.registerEvent("recorded", order, all(run(({ inputs }) => inputs.n > 3)), base.state.round.set(1));
base.registerEvent("state", order, all(run(({ local, inputs }) => local.round > inputs.n)), base.state.round.set(1));
base.registerEvent("shared", order, all(run(({ inputs, api }) => inputs.n > 3 && api.time > 5)), base.state.round.set(1));
export default definePackage({ root: "full", classes: [base, player] });
`);
  assert.deepEqual(errors, []);
  const { classes, root } = await verifyScopedPackage(games!, { timeoutMs: 2_000 });
  const field = (name: string) => root!.fields.find(item => item.field === name)!;
  // Nothing names `global`, so its fields keep their proofs; `round` is any value.
  assert.deepEqual([field("score").neverDecreases.status, field("score").writtenOnce.status], ["proven", "proven"]);
  assert.equal(field("round").neverDecreases.status, "unknown");
  // Only a callback writes `level`.
  assert.deepEqual([field("level").neverDecreases.status, field("level").writtenOnce.status], ["unknown", "unknown"]);
  // A guard that reads only what the event recorded gives the same answer whatever the state.
  const monotonic = (name: string) => classes.flat().find(item => item.operation === name)!.predicateMonotonicity.status;
  assert.deepEqual(["recorded", "state", "shared"].map(monotonic), ["proven", "unknown", "unknown"]);
});

test("the verifier counts what a callback pushes and schedules", async () => {
  const { games, errors } = await compile(apiProject(`
base.registerEvent("win", base.state.count.atMost(0), run(({ local, api }) => { local.count = 1; api.push("won", { by: 1 }); }));
player.registerEvent("later", due(), player.state.gold.set(1));
player.registerEvent("e", run(({ api }) => { api.schedule("later", 2000); }));`));
  assert.deepEqual(errors, []);
  const { root } = await verifyScopedPackage(games!, { timeoutMs: 2_000 });
  const won = root!.timelineEvents.find(item => item.timelineEvent === "won")!;
  assert.deepEqual(won.emitters, ["win"]);
  assert.equal(won.once.status, "unknown");
});

test("a callback under a full root schedules on the Bayou runtime", async () => {
  const body = (call: string) => `player.registerEvent("later", due(), player.state.gold.set(1));
player.registerEvent("e", run(({ api }) => { ${call} }));`;
  const { games, errors } = await compile(apiProject(body(`api.schedule("later", 2000);`), `root: "full"`));
  assert.deepEqual(errors, []);
  const logic = runtimeGameSource(games!.find(item => item.classInfo?.name === "player")!);
  assert.match(logic, /"e\\tschedule\\tlater\\t1\\t0\\t0\\nc\\t/);
});

test("a callback is no action: neither a sequence nor an array takes one", async () => {
  const gold = "player.state.gold.add(1)", callback = "run(({ local }: any) => { local.gold = 1; })";
  // The types refuse it, and so does the build when they are got around.
  assert.match((await refusedAction(`sequence(${gold}, ${callback})`)).join(), /not assignable to parameter of type 'ActionTree'/);
  for (const action of [`sequence(${gold}, step)`, `sequence(step)`, `sequence(sequence(step), ${gold})`, `sequence([step])`, `[step] as any`]) {
    assert.match((await refusedAction(action, {}, `const step: any = ${callback};`)).join(), /it cannot be in a sequence/, action);
  }
  assert.deepEqual(await refusedAction(callback), []);
  // A handler takes a callback, a stable action or an action; the callback is neither of the others.
  assert.match((await refusedAction(callback, {}, `import type { Action, Handler, StableAction } from ${authoringImport};
const handlers: Handler[] = [${gold}, player.state.badge.raise(), ${callback}];
const action: Action = player.state.badge.raise();
const stable: StableAction[] = [player.state.badge.raise(), ${callback}];`)).join(), /^game\.ts:\d+: Type 'Run<LooseCallback>' is missing .* from type 'StableAction'/);
});

test("run() marks a JS callback: anywhere else a function is refused, or is the build's", async () => {
  const build = async (body: string) => (await compile(readsProject(body))).errors.join();
  const wrap = /Give a JS callback, which runs on the devices, in run\(\)/;
  for (const body of ['player.registerEvent("e", f);', 'player.registerEvent("e", f, player.state.gold.set(1));',
    'player.registerEvent("e", all(f), player.state.gold.set(1));', 'player.onEnter(stall, () => f);',
    'player.registerEvent("e", guards([f, player.state.gold.set(1)]));', 'player.registerEvent("e", guards([any, f]));',
    "sale.onSettled(f);", 'player.registerEvent("e", run(1 as any));', 'player.registerEvent("e", (run as any)());']) {
    assert.match(await build(`const f: any = ({ local }: any) => { local.gold = 1; };\n${body}`), wrap, body);
  }
  // Where the types refuse it, the build still says so.
  for (const body of ['player.registerEvent("e", ({ local }) => { local.gold = 1; });', 'sale.onFailed(({ local }) => {});',
    'player.registerEvent("e", guards([any, ({ local }: any) => {}]));', "player.onEnter(stall, ({ local }: any) => { local.gold = 1; });"]) {
    assert.match(await build(body), wrap, body);
  }
  assert.match(await build("run(() => {});"), /This JS callback is not part of any event/);
  // An encounter's function is the build's, which runs it: it cannot touch the state.
  assert.match(await build("player.onEnter(stall, (({ local }: any) => { local.gold = 1; }) as any);"), /code that runs on the devices goes in run\(\)/);
  assert.match(await build("player.onEnter(stall, (() => {}) as any);"), /an encounter's function returns its action/);

  // Never in a sequence or an array, however deep.
  const step = "const step = run(({ local }: any) => { local.gold = 1; });\n";
  for (const action of ["[player.state.gold.set(1), step]", "sequence(step as any)", "[guards([any, step])]",
    "sequence(player.state.gold.set(1), match(player.state.gold, [1, guards([any, step])]))", "guards([any, [step]])"]) {
    for (const body of [`player.registerEvent("e", ${action} as any);`, `player.onEnter(stall, () => ${action} as any);`,
      `sale.onSettled(${action} as any);`]) {
      assert.match(await build(step + body), /it cannot be in a sequence|not assignable to type 'ActionTree'/, body);
    }
  }
});

test("run() stands in an encounter, in its function, and in an arm of guards and match", async () => {
  const { games, errors } = await compile(readsProject(`
player.onEnter(stall.near, run(({ local, neighbor }) => { if (local.gold && neighbor.state.open > 2 || !neighbor.id) local.gold = neighbor.state.open; }));
player.onEnter(stall.far, (self, other) => run(({ local, neighbor }) => { local.gold = neighbor.state.open * 10; }));
player.onEnter(base2, (self, other) => guards([self.state.gold.atLeast(500), self.state.gold.set(0)],
  [run(({ local, neighbor }) => local.gold > 1 && neighbor.state.n > 1), run(({ local, neighbor }) => { local.gold = neighbor.state.n; })]));
player.registerEvent("e", match(player.state.gold, [1, run(({ local }) => { local.gold = 2; })], [any, player.state.gold.set(1)]));`)
    .replace("export const sale", `export const base2 = new DeviceClass("other", { state: object({ n: neighborhood.number({ min: 0, max: 9 }, 0) }) });
export const sale`).replace("classes: [base, player, stall]", "classes: [base, base2, player, stall]"));
  assert.deepEqual(errors, []);
  const game = games!.find(item => item.classInfo?.name === "player")!;
  const named = (name: string) => game.operations.find(item => (item.key ?? item.name) === name)!;
  const code = (name: string, capture: string) => named(name).captures!.find(item => item.name === capture)!.code;
  const player = run(game);

  // The ordinary values of a callback take every operator: none is the build's.
  const near = "enter_stall", far = "enter_stall~2", other = "enter_other:1";
  assert.ok(player.event(near, { [code(near, "id")]: 0, [code(near, "state.open")]: 4 }));
  assert.equal(player.field("gold"), 4);
  assert.ok(player.event(far, { [code(far, "id")]: 7, [code(far, "state.open")]: 3 }));
  assert.equal(player.field("gold"), 30);
  assert.ok(!player.event(other, { [code(other, "id")]: 7, [code(other, "state.n")]: 1 }));
  assert.ok(player.event(other, { [code(other, "id")]: 7, [code(other, "state.n")]: 9 }));
  assert.equal(player.field("gold"), 9);
  assert.ok(player.event("e:1"));
  assert.ok(player.event("e:0"));
  assert.equal(player.field("gold"), 2);
});

test("run() refuses what exists only in the build, in plain words", async () => {
  const inside = async (body: string, parameters = "self, other") =>
    (await compile(readsProject(`player.onEnter(stall, (${parameters}) => run(({ local, neighbor }) => { ${body} }));`))).errors.join();
  for (const [body, name] of [["local.gold = other.state.open as any;", "other"], ["if (self.state.gold) local.gold = 1;", "self"],
    ["local.gold = self.state.gold.atLeast(1) ? 1 : 0;", "self"], ["if (other.id === 1 as any) local.gold = 1;", "other"]]) {
    assert.match(await inside(body), new RegExp(`cannot use "${name}": it exists only in the build`), body);
  }
  // Taken apart too: nothing of the neighbor reaches the device as an empty object.
  assert.match(await inside("local.gold = state.open as any;", "self, { state }"), /cannot use "state": it exists only in the build/);
  assert.match(await inside("local.gold = state.gold as any;", "{ state }"), /cannot use "state": it exists only in the build/);
  assert.match(await inside("if (player.state.gold) local.gold = 1;"), /"player": it is a game-definition value/);
});

test("a callback is found by its value, wherever it was written", async () => {
  const { games, errors } = await compile(project(`import other, { named } from "./other.js";
function buy({ local }: any) { local.gold = 1; }
let chosen = ({ local }: any) => { local.gold = 2; };
chosen = ({ local }: any) => { local.gold = 3; };
const typed = (({ local }) => { local.gold = 4; }) satisfies CallbackOf<typeof player>;
const cast = (({ local }: any) => { local.gold = 5; }) as CallbackOf<typeof player>;
const table = { hit: ({ local }: any) => { local.gold = 6; } };
const onHit = (name: string, callback: CallbackOf<typeof player>) => player.registerEvent(name, run(callback));
onHit("wrapped", ({ local }) => { local.gold = 7; });
player.registerEvent("buy", run(buy));
player.registerEvent("chosen", run(chosen));
player.registerEvent("typed", run(typed));
player.registerEvent("cast", run(cast));
player.registerEvent("table", run(table.hit));
player.registerEvent("named", run(named));
player.registerEvent("other", run(other));`), { "other.ts": "const eight = 8;\nexport function named({ local }: any) { local.gold = eight; }\n" +
    "export default function ({ local }: any) { local.gold = eight + 1; }\n" });
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  const events = ["buy", "", "chosen", "typed", "cast", "table", "wrapped", "named", "other"];
  for (const [index, event] of events.entries()) {
    if (!event) continue;
    player.event(event);
    assert.equal(player.field("gold"), index + 1, event);
  }
  for (const callback of ["async ({ local }: any) => { local.gold = 1; }", "function* ({ local }: any) { local.gold = 1; }"]) {
    assert.match((await refused(callback)).join(), /neither async nor a generator|not assignable/, callback);
  }
  assert.match((await refused("f", {}, "const f = { m({ local }: any) { local.gold = 1; } }.m;")).join(), /cannot find this JS callback's function/);
});

test("a callback's top-level values are those the definition leaves", async () => {
  const { games, errors } = await compile(project(`
const prices: Record<string, number> = {};
prices.apple = 3;
const list: number[] = [];
for (let i = 1; i < 4; ++i) list.push(i);
let bonus = 1;
bonus = 7;
const { a, b: [c] } = { a: 2, b: [20] };
const total = () => list[0] + list[1] + list[2] + bonus + a + c;
class Base { k = 1; }
class Scale extends Base { by(x: number) { return x * this.k; } }
const scale = () => new Scale();
player.registerEvent("buy", run(({ local }) => { local.gold = total() + scale().by(prices.apple); })); // A comment ends the file.`));
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  player.event("buy");
  assert.equal(player.field("gold"), 6 + 7 + 2 + 20 + 3);
  assert.match((await refused("({ local }) => { local.gold = f(); }", {}, "let f = () => 1; f = () => 2;")).join(), /"f": a top-level variable/);
});

test("a class's callbacks share one bundle, whose problems point at their source", async () => {
  const { games, errors } = await compile(project(`import { twice } from "./lib.js";
const helper = (x: number) => twice(x) + 1;
player.registerEvent("a", run(({ local }) => { local.gold = helper(1); }));
player.registerEvent("b", run(({ local }) => { local.gold = helper(2); }));`), { "lib.ts": "export const twice = (x: number) => x * 2;\n" });
  assert.deepEqual(errors, []);
  assert.equal(games![0].callbackCode!.match(/x \* 2/g)!.length, 1);
  assert.equal(games![0].callbackCode!.match(/__tetRegister\(/g)!.length, 2);
  const errorsAt = (await compile(project(`const helper = () => {
  return Math.random();
};
player.registerEvent("a", run(({ local }) => {
  local.gold = helper();
  local.gold = Date.now();
}));`))).errors;
  assert.deepEqual(errorsAt.map(item => item.split(" ")[0]).sort(), ["game.ts:13:", "game.ts:9:"]);
});

test("the build refuses what the devices' JS engine lacks", async () => {
  for (const [body, message] of [
    ["local.gold = [1].includes(1) ? 1 : 0;", /\.includes\(\)/], ["local.gold = Object.values({ a: 1 })[0];", /Object\.values/],
    ["local.gold = Number.isInteger(1) ? 1 : 0;", /Number\.isInteger/], ["local.gold = Math.hypot(3, 4);", /Math\.hypot/],
    ["local.gold = Array.from([1])[0];", /Array\.from/], ["local.gold = (Object as any)['values']({ a: 1 })[0];", /Object\.values/], ["const \u017e = 1; local.gold = \u017e;", /only ASCII/],
    ["local.gold = [1, , 3].length;", /with a hole/], ["if (/(?<y>a)/.test('a')) local.gold = 1;", /named groups/],
    ["function* gen() { yield 1; } for (const v of gen()) local.gold += v;", /generators/],
    ["class A { #p = 1; get() { return this.#p; } } local.gold = new A().get();", /#private/],
    ["try { local.gold = 1; } catch (e) { local.gold = 2; } try { local.gold = 1; } catch (e) { local.gold = 2; }", /two catch variables/],
  ] as const) assert.match((await refused(`({ local }) => { ${body} }`)).join(), message, body);
  // A game's own method of such a name is its own.
  assert.deepEqual(await refused("({ local }) => { if (box.includes(1)) local.gold = 1; }", { "lib.ts": "export const box = { includes(x: number) { return x === 1; } };" },
    'import { box } from "./lib.js";'), []);
});

test("a callback may not keep state in a member of a top-level object, or in a regular expression", async () => {
  assert.match((await refused("({ local }) => { state.log.push(local.gold); }", {}, "const state = { log: [] as number[] };")).join(), /changes top-level "state" with push/);
  assert.match((await refused("({ local }) => { if (re.test('ab')) local.gold = 1; }", {}, "const re = /b/g;")).join(), /flag g or y/);
  assert.deepEqual(await refused("({ local }) => { if (re.test('ab')) local.gold = 1; }", {}, "const re = /b/i;"), []);
});

test("a callback that acts on its neighbor needs present(n), and respond a guard", async () => {
  const build = async (body: string) => (await compile(readsProject(body))).errors.join();
  assert.match(await build('player.registerEvent("e", stand, run(({ local, neighbor }) => { local.gold = neighbor.state.open; }));'), /must test present\(n\)/);
  assert.match(await build('player.registerEvent("e", stand, run(({ api }) => { api.start("sale", { tip: 1 }); }));'), /must test present\(n\)/);
  assert.equal(await build('player.registerEvent("e", stand, run(({ local }) => { local.gold = 1; }));'), "");
  assert.match(await build("const open: any = run(({ local }: any) => local.till < 3); sale.respond(open);"), /takes a guard and an action/);
  assert.match(await build("sale.respond(run(({ local }) => local.till < 3));"), /not assignable|takes a guard and an action/);
  assert.equal(await build("sale.respond(run(() => true), run(({ local }) => { local.till = 1; }));"), "");
});

test("a callback may name a container and an info field of one name", async () => {
  const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, all } from ${authoringImport};
export const player = new DeviceClass("player", {
  info: object({ log: local.number({ min: 0, max: 9 }, 4) }), state: object({ log: local.ring(4, { max: 9 }) }),
});
player.registerEvent("add", all(run(({ local, info }) => local.log.size() < info.log)), run(({ local, info }) => { local.log.append(info.log); }));
export default definePackage({ classes: [player], root: "partial" });
`);
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  assert.ok(player.event("add"));
  assert.deepEqual(player.containers[0], [4]);
});

test("a callback on a full root's root class reads the shared fields, and writes none", async () => {
  const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, global, environment, event } from ${authoringImport};
export const base = new DeviceClass("base", { state: object({ round: global.number({ min: 0, max: 9 }, 0), total: environment.GCounter() }) }, { singleton: true });
export const player = new DeviceClass("player", { state: object({ gold: local.number({ min: 0, max: 9 }, 5) }) });
base.timelineEvent("won", { by: event.u32(0, 9) });
base.registerEvent("read", run(({ global, api }) => { if (api.read("total") >= 5) global.round = 2; }));
base.registerEvent("write", run(({ api }) => { api.add("total", 1); }));
export default definePackage({ root: "full", classes: [base, player] });
`);
  assert.deepEqual(errors, []);
  const base = run(games![0], true);
  base.lvars[0] = 5;
  assert.ok(base.event("read"));
  assert.equal(base.field("round"), 2);
  assert.throws(() => base.event("write"), /total cannot be written here/);
});

test("the checker reports no disproof through a callback guard, and proves once beside a callback", async () => {
  const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, event, all } from ${authoringImport};
export const base = new DeviceClass("base", { state: object({ done: local.Flag(), count: local.number({ min: 0, max: 9 }, 0), other: local.number({ min: 0, max: 9 }, 0) }) }, { singleton: true });
const c = event.capture({ amount: event.u32(0, 50) });
const ask = base.request("ask", event.capture({ n: event.u32(0, 9) }), base.state.other.set(1));
const won = base.timelineEvent("won", { by: event.u32(0, 9) }, { once: true });
base.registerEvent("win", base.state.count.atMost(0), base.state.count.set(1), );
base.registerEvent("idle", run(({ inputs }: any) => {}));
export const player = new DeviceClass("player", { state: object({ gold: local.number({ min: 0, max: 9 }, 5) }) });
player.registerEvent("send", c, all(run(({ inputs }) => inputs.amount <= 9)), ask.send({ n: c.amount }));
export default definePackage({ root: "partial", classes: [base, player] });
`);
  assert.deepEqual(errors, []);
  const { classes, root } = await verifyScopedPackage(games!, { timeoutMs: 2_000 });
  assert.equal(classes.flat().find(item => item.operation === "send")!.outputBounds.status, "unknown");
  assert.equal(root!.timelineEvents[0].once.status, "proven");
});

test("a top-level variable that is no plain data and no function is refused, and in a module runs whole", async () => {
  for (const top of ["const cards: any[] = []; function card(play: any) { cards.push({ play }); } card(() => 1);", "const cards: any = { f: () => 1 };",
    "class C { k = 1; } const cards: any = new C();", "const make = (k: number) => () => k; const cards: any = make(2);",
    "const { cards, other }: any = { cards: () => 1, other: 2 };"]) {
    assert.match((await refused("({ local }: any) => { if (cards) local.gold = 1; }", {}, top)).join(), /"cards": a top-level variable of the game's file/, top);
  }
  const { games, errors } = await compile(project(`import { cards, deck } from "./cards.js";
player.registerEvent("a", run(({ local }) => { for (const card of cards) local.gold += card.play(); local.gold += deck.get(0); }));`), { "cards.ts": `
export const cards: { play: () => number }[] = [];
function card(play: () => number) { cards.push({ play }); }
card(() => 3);
card(() => 4);
function makeDeck() { const items: number[] = []; return { add(x: number) { items.push(x); }, get: (i: number) => items[i] }; }
export const deck = makeDeck();
deck.add(5);
` });
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  player.event("a");
  assert.equal(player.field("gold"), 10 + 3 + 4 + 5);
  // What a module runs only as it loads may fill its variables; not what a callback may call too.
  for (const [body, refusedAt] of [["[1, 2].forEach(x => { o.push(x); }); export const use = () => o[0];", ""],
    ["(() => { o.push(1); })(); export const use = () => o[0];", ""], ["const add = (x: number) => { o.push(x); }; add(1); export const use = () => o[0];", ""],
    ["function add(x: number) { o.push(x); if (x) add(x - 1); } add(1); export const use = () => o[0];", ""],
    ["const add = (x: number) => { o.push(x); }; add(1); export const use = () => { add(2); return o[0]; };", "push"],
    ["function add(x: number) { o.push(x); } add(1); export const use = () => [1].map(add)[0] as any;", "push"],
    ["export const use = () => { [1].forEach(x => { o.push(x); }); return 1; };", "push"], ["export const use = () => { (() => { o.push(1); })(); return 1; };", "push"]]) {
    const found = (await refused("({ local }) => { local.gold = use(); }", { "lib.ts": `const o: number[] = [];\n${body}` }, 'import { use } from "./lib.js";')).join();
    assert.equal(found.includes("with push()"), !!refusedAt, `${body} ${found}`);
  }
  // Functions that all call each other cost the check no more.
  const names = Array.from({ length: 14 }, (_, i) => `f${i}`);
  const web = names.map(name => `function ${name}(x: number): number { return x ? ${names.map(item => `${item}(x - 1)`).join(" + ")} : 1; }`).join("\n");
  const started = Date.now();
  assert.deepEqual(await refused("({ local }) => { local.gold = f0(1); }", { "web.ts": `${web}\nexport { f0 };` }, 'import { f0 } from "./web.js";'), []);
  assert.ok(Date.now() - started < 10_000, "quick");
  // A value of many links, which no callback uses, costs the build nothing.
  assert.deepEqual(await refused("({ local }) => { local.gold = 1; }", {}, `const grid: any[] = Array.from({ length: 400 }, (_, id) => ({ id }));
grid.forEach((room, i) => { room.n = grid[i - 20]; room.s = grid[i + 20]; room.e = grid[i + 1]; room.w = grid[i - 1]; });`), []);
});

test("a declaration of several, and an overloaded function are copied", async () => {
  const { games, errors } = await compile(project(`
const MAX = 5, clamp = (x: number) => Math.min(MAX, x);
const make = (k: number) => ({ rate: k, scale: (x: number) => x * k }), scale = (x: number) => make(3).scale(x);
const { rate } = make(3);
function f(a: number): number;
function f(a: string): number;
function f(a: any) { return Number(a); }
const table = (() => { const out: number[] = []; for (let i = 0; i < 3; ++i) out.push(i); return out; })();
player.registerEvent("a", run(({ local }) => { local.gold = MAX + clamp(9) + rate; }));
player.registerEvent("b", run(({ local }) => { local.gold = clamp(9) + scale(2) + rate + f("4") + table[2]; }));`));
  assert.deepEqual(errors, []);
  const player = run(games![0]);
  player.event("a");
  assert.equal(player.field("gold"), 13);
  player.event("b");
  assert.equal(player.field("gold"), 5 + 6 + 3 + 4 + 2);
});

test("more of what the engine lacks", async () => {
  for (const [body, message] of [
    ["const a = [1]; for (const k of a.keys()) local.gold += k;", /\.keys\(\)/], ["local.gold = 'ab'.substr(1).length;", /\.substr\(\)/],
    ["if (/(?<=a)b/.test('ab')) local.gold = 1;", /lookbehind/], ["if (/\\p{L}/u.test('a')) local.gold = 1;", /lookbehind or/],
    ["class V { n: number; constructor(...v: number[]) { this.n = v[0]; } } local.gold = new V(...[1]).n;", /spread the arguments of new/],
    ["class E extends Error {} local.gold = new E() ? 1 : 0;", /extend a built-in/], ["local.gold = new Map().size;", /engine lacks it/],
    ["for (const e of [1]) local.gold += e; try { local.gold = 1; } catch (e) { local.gold = 2; }", /catch variable "e"/],
  ] as const) assert.match((await refused(`({ local }) => { ${body} }`)).join(), message, body);
  assert.deepEqual(await refused("({ local }) => { local.gold = Object.keys({ a: 1 }).length; }"), []);
  // A function called in place is one of its own, in a callback or a module.
  assert.deepEqual(await refused("({ local }) => { try { local.gold = tab(1); } catch (e) { local.gold = (() => { try { return 1; } catch (e) { return 2; } })(); } }",
    { "tab.ts": "export const tab = (() => { const o: number[] = []; [1, 2].forEach(x => { o.push(x); }); return (i: number) => o[i]; })();\nexport function first(..._: number[]) { return arguments[0]; }\n" }, 'import { tab, first } from "./tab.js"; const use = () => first(1);'), []);
});

test("a guard inside all() is typed by its event's captures, and a device field takes 0", async () => {
  const caps = "const caps = event.capture({ n: event.u32(0, 9) });\n";
  assert.match((await compile(project(`${caps}player.registerEvent("a", caps, all(run(({ inputs }) => inputs.zz > 1)), run(({ local }) => { local.gold = 1; }));`))).errors.join(), /'zz' does not exist/);
  assert.match((await compile(project(`${caps}player.registerEvent("a", caps, all(run(({ local }) => local.zz > 1)), run(({ local }) => { local.gold = 1; }));`))).errors.join(), /'zz' does not exist/);
  assert.deepEqual((await compile(project(`${caps}player.registerEvent("a", caps, all(run(({ inputs }) => inputs.n > 1)), run(({ local, inputs }) => { local.gold = inputs.n; }));`))).errors, []);
  assert.deepEqual((await compile(`import { definePackage, DeviceClass, run, object, local } from ${authoringImport};
const d = new DeviceClass("d", { state: object({ who: local.device() }) });
d.registerEvent("e", run(({ local, api }) => { local.who = local.who === api.self ? 0 : api.self; }));
export default definePackage({ root: "partial", classes: [d] });`)).errors, []);
});

test("a callback's this and unnamed parts are refused in those words", async () => {
  const held = "class R { k = 3; run = ({ local }: any) => { local.gold = this.k; }; }\nplayer.registerEvent(\"x\", run(new R().run));";
  assert.match((await refused("({ local }) => { local.gold = 1; }", {}, held)).join(), /A JS callback has no this/);
  const method = "const h: any = { run: function (this: any, { local }: any) { this.n = 1; } }; player.registerEvent(\"x\", run(h.run));";
  assert.match((await refused("({ local }) => { local.gold = 1; }", {}, method)).join(), /A JS callback has no this/);
  assert.deepEqual(await refused("({ local }) => { const o = { n: 2, get() { return this.n; } }; local.gold = o.get(); }"), []);
  assert.match((await refused("((parts: any) => { parts.local.gold = 1; }) as any")).join(), /must list them in braces/);
});

test("the build loads each class in the devices' engine with each of its adapters, after the guests it hosts", async () => {
  const directory = await mkdtemp(join(tmpdir(), "tet-engine-"));
  const engine = join(directory, "tet_simulator.mjs");
  const loads: string[] = [];
  (globalThis as any).tetLoads = loads;
  await writeFile(engine, 'export default () => ({ loadLogic: (classes, bytes) => { globalThis.tetLoads.push(`${classes.map(item => !!item[0] && !!item[1])} ${bytes}`); return classes.length > 1 && bytes < 25000 ? "SyntaxError: not enough memory" : ""; } });');
  const before = process.env.TET_ENGINE;
  process.env.TET_ENGINE = engine;
  try {
    const result = await buildGame(join(here, "../../games/card-trucks/tsconfig.json"), join(directory, "out"));
    assert.deepEqual([...new Set(loads)].filter(item => item.endsWith(" 24576")).sort(), ["true 24576", "true,true 24576"]);
    assert.match(result.diagnostics.map(item => ts.flattenDiagnosticMessageText(item.messageText, " ")).join(),
      /needs about 24\.\d KiB of memory with its adapter and its guests \(truck\), and has 24\.0 KiB/);
  } finally {
    if (before === undefined) delete process.env.TET_ENGINE; else process.env.TET_ENGINE = before;
    await rm(directory, { recursive: true });
  }
});

test("a callback uses no arguments object", async () => {
  assert.match((await refused("function ({ local }: any) { const all: any = arguments; all[0].other = 1; }")).join(), /cannot use arguments/);
});

test("the checker takes a callback to change every scope of state it names, and a guard of any to be no proof", async () => {
  for (const scope of ["local", "neighborhood", "global"]) {
    const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local, neighborhood, global, event, all } from ${authoringImport};
const n = { min: 0, max: 9 };
export const base = new DeviceClass("base", { state: object({ local1: local.number(n, 0), neighborhood1: neighborhood.number(n, 0), global1: global.number(n, 0) }) }, { singleton: true });
base.timelineEvent("won", { by: event.u32(0, 9) });
base.registerEvent("change", run(({ ${scope} }) => { ${scope}.${scope}1 = 3; }));
const order = event.capture({ n: event.u32(0, 9) });
base.registerEvent("guard", order, all(run(({ ${scope} }) => ${scope}.${scope}1 > 1)), base.state.local1.set(1));
for (const [name, field] of Object.entries(base.state)) base.registerEvent("up" + name, field.atMost(0), field.set(1));
export const player = new DeviceClass("player", { state: object({ gold: local.number(n, 5) }) });
export default definePackage({ root: "full", classes: [base, player] });
`);
    assert.deepEqual(errors, []);
    const { classes, root } = await verifyScopedPackage(games!, { timeoutMs: 2_000 });
    for (const name of ["neighborhood", "global"]) {
      const { neverDecreases, writtenOnce } = root!.fields.find(item => item.field === `${name}1`)!;
      const status = name === scope ? "unknown" : "proven";
      assert.deepEqual([neverDecreases.status, writtenOnce.status], [status, status], `${scope}: ${name}`);
    }
    assert.equal(classes.flat().find(item => item.operation === "guard")!.predicateMonotonicity.status, "unknown", scope);
  }
});

test("under \"always\", a callback leaves every replayed property unknown", async () => {
  for (const body of ["player.state.gold.atLeast(1), run(({ local }) => { local.gold = 1; })", "run(({ local }) => local.gold > 1), player.state.gold.set(1)"]) {
    const { games, errors } = await compile(`import { definePackage, DeviceClass, run, object, local } from ${authoringImport};
export const player = new DeviceClass("player", { state: object({ gold: local.number({ min: 0, max: 9 }, 5) }) });
player.registerEvent("e", ${body}, player.state.gold.set(2));
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
`);
    assert.deepEqual(errors, []);
    const result = (await verifyScopedPackage(games!, { timeoutMs: 2_000 })).classes.flat()[0];
    for (const key of ["invariantPreservation", "preconditionStability", "commutativity", "invariantConfluence"] as const) {
      assert.equal(result[key].status, "unknown", `${body}: ${key}`);
    }
  }
});

test("a callback with an api records the game time, in a guard, a merge or a reaction too", async () => {
  const { games, errors } = await compile(apiProject(`
player.registerEvent("guard", all(run(({ api }) => api.time > 5)), player.state.gold.set(1));
player.registerEvent("none", all(run(({ local }) => local.gold > 5)), player.state.gold.set(1));
const note = base.timelineEvent("note", { n: event.u32(0, 9) });
player.on(note, all(run(({ api }) => api.time > 5)), player.state.gold.set(1));
stall.on(note, run(({ local, api }) => { local.till = api.time > 5 ? 1 : 0; }));`));
  assert.deepEqual(errors, []);
  const game = (name: string) => games!.find(item => item.classInfo?.name === name)!;
  assert.deepEqual(game("player").operations.map(item => !!item.timed), [true, false]);
  assert.deepEqual([game("player").reactions![0].timed, game("stall").reactions![0].timed], [true, true]);
});

test("a callback pushes at most once an event, and a once event it alone leaves unproven is a warning", async () => {
  const check = async (body: string) => {
    const { games, errors } = await compile(apiProject(body));
    assert.deepEqual(errors, []);
    const { root } = await verifyScopedPackage(games!, { timeoutMs: 2_000 });
    const diagnostics: ts.Diagnostic[] = [];
    applyRootVerification(games!.find(item => item.package)!, root, diagnostics);
    return { base: run(games![0]), found: diagnostics.map(item => `${ts.DiagnosticCategory[item.category]}: ${item.messageText}`) };
  };
  const twice = await check('base.registerEvent("twice", run(({ api }) => { api.push("won", { by: 1 }); api.push("won", { by: 2 }); }));');
  assert.throws(() => twice.base.event("twice"), /at most one push/);
  assert.equal(twice.found.length, 1);
  assert.match(twice.found[0], /^Warning: .*JS callbacks \(twice\)/);
  // A callback that names api, beside a DSL push that is once, or is not.
  const won = (guard: string) => `const won = base.timelineEvent("over", { by: event.u32(0, 9) }, { once: true });
base.registerEvent("win", ${guard}sequence(base.state.count.set(1), won.push({ by: 1 })));
base.registerEvent("look", run(({ api }) => { api.self; }));`;
  const over = (found: string[]) => found.filter(item => item.includes('"over"'));
  const fine = over((await check(won("base.state.count.atMost(0), "))).found);
  assert.equal(fine.length, 1);
  assert.match(fine[0], /^Warning: .*\(look\)/);
  const broken = over((await check(won(""))).found);
  assert.equal(broken.length, 1);
  assert.match(broken[0], /^Error: .*disproven/);
});
