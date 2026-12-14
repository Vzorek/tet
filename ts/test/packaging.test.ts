import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { Script, runInNewContext } from "node:vm";
import { adapterGame as gameOf } from "../analysis/adapter-core.js";
import { probeAdapter } from "../analysis/adapter-bundle.js";
import { es5Violations } from "../analysis/adapter-core.js";
import { buildGame, type BuildResult } from "../analysis/game-build.js";
import type { BuildOptions } from "../analysis/game-compiler.js";
import { formatVersion } from "../analysis/format.js";
import { formatSizes } from "../analysis/package-size.js";
import { formatDiagnostic } from "../analysis/project.js";
import { capacityProblems, encodeRuntimePackage, maxPackageSize, packageLimits, type RuntimePackage } from "../analysis/runtime-package.js";
import { fnv1a32, stableSetupKey } from "../analysis/setup-keys.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const imports = `import { definePackage, defineGame, deviceClass, setup, event, Sum, number } from ${JSON.stringify(authoring)};\n`;
const golden = fileURLToPath(new URL("../../../test/fixtures/package-golden.hex", import.meta.url));

type Files = Record<string, string>;

async function project(files: Files, run: (build: (options?: BuildOptions) => Promise<{
  result: BuildResult; output: string; report: string;
}>, dir: string) => Promise<void>): Promise<void> {
  const dir = await mkdtemp(join(tmpdir(), "tet-packaging-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    for (const [name, content] of Object.entries(files)) {
      await mkdir(dirname(join(dir, name)), { recursive: true });
      await writeFile(join(dir, name), name === "game.ts" ? imports + content : content);
    }
    let serial = 0;
    await run(async options => {
      const output = join(dir, `out-${++serial}`);
      const result = await buildGame(join(dir, "tsconfig.json"), output, { resourceLimit: 0, ...options });
      return { result, output, report: result.diagnostics.map(item => formatDiagnostic(item)).join("") };
    }, dir);
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

/** Reads the setup sections of a package back, independently of the encoder. */
function decodeSetup(bytes: Uint8Array) {
  const view = Buffer.from(bytes);
  let at = 0;
  const u = (width: 1 | 2 | 4) => { const value = view.readUIntLE(at, width); at += width; return value; };
  const str = (width: 1 | 2 | 4) => { const length = u(width); const text = view.toString("utf8", at, at + length); at += length; return text; };
  assert.equal(u(1), 71);
  const header = { format: u(2), name: str(2), revision: u(4), paused: u(1), root: u(1) };
  const hash = u(4);
  const tableStart = at;
  const keys = Array.from({ length: u(2) }, () => ({
    key: u(4), name: str(1), kind: u(1), min: u(4), max: u(4),
    labels: Array.from({ length: u(1) }, () => ({ label: str(1), value: u(4) })),
  }));
  assert.equal(hash, fnv1a32(view.subarray(tableStart, at)));
  const environment = Array.from({ length: u(1) }, () => ({ code: u(4), kind: u(1), a: u(4), b: u(4) }));
  const classes = Array.from({ length: u(2) }, () => {
    const name = str(2);
    const flags = u(1);
    assert.equal(flags & 4, 0, "no guest layouts here");
    const advertise = flags & 8 ? { periodMs: u(4), values: Array.from({ length: u(1) },
      () => ({ code: u(4), width: u(1), min: u(4) })) } : undefined;
    const mask = flags & 16 ? u(4) : 0;
    const listens = Array.from({ length: 32 }, (_, index) => index).filter(index => (mask >>> index) & 1)
      .map(classIndex => ({ classIndex, leaveMs: u(4) }));
    const responds = flags & 32 ? u(4) : 0;
    return { name, flags, advertise, listens, responds, required: Array.from({ length: u(1) }, () => u(2)), logic: str(4) };
  });
  const adapters = Array.from({ length: u(2) }, () => ({ classIndex: u(2), deviceType: str(1), code: str(4) }));
  const deviceTypes = Array.from({ length: u(1) }, () => {
    const deviceType = str(1);
    const touch = view.readInt8(at++);
    const near = view.readInt8(at++);
    return { deviceType, touch, near, neighborhoodBytes: u(2), transactionBytes: u(2) };
  });
  const published = Array.from({ length: u(1) }, () => ({ code: u(4), width: u(1) }));
  const expectedHours = u(1);
  const autoMergeAfter = u(4);
  const invariants = str(4);
  const schedule = Array.from({ length: u(1) }, () => ({ action: u(1), clock: u(1), flags: u(1), time: u(4) }));
  const lateEvents = Array.from({ length: u(1) }, () => ({ type: u(1), late: u(1) }));
  assert.equal(at, view.length);
  return { header, keys, environment, classes, adapters, deviceTypes, published, expectedHours, autoMergeAfter, invariants, schedule,
    lateEvents };
}

const twoClasses = `
  const game = defineGame({ params: { season: setup.number() },
    state: { global: { found: Sum(setup.number()), storms: Sum(setup.random.u32(1, 3)) } },
  });
  export const player = deviceClass({
    name: "player",
    params: { team: setup.number({ min: 0, max: 3 }, { values: { red: 0, blue: 1 } }) },
    state: { local: { points: number(0) } },
  });
  const inputs = player.input("score", { amount: event.u32(1, 5) });
  player.on(inputs, player.state.local.points.add(inputs.amount))
    .precondition(player.state.local.points.atLeast(0));
  player.on("find", game.state.global.found.add(1));
`;

test("setup keys are stable hashes, unchanged by reordering and added declarations", async () => {
  const reordered = `
    export const player = deviceClass({
      name: "player",
      state: { local: { bonus: number(setup.number()), points: number(0) } },
      params: { team: setup.number({ min: 0, max: 3 }, { values: { blue: 1, red: 0 } }) },
    });
    const game = defineGame({ state: { global: { storms: Sum(setup.random.u32(1, 3)), found: Sum(setup.number()) } },
      params: { season: setup.number(), alpha: setup.number() },
    });
    const scout = deviceClass({ name: "scout", state: { local: { range: number(setup.number()) } } });
    export default definePackage({ root: "partial", classes: [scout, player] });
  `;
  const packages: ReturnType<typeof decodeSetup>[] = [];
  for (const source of [twoClasses + `export default definePackage({ root: "partial", classes: [player] });`, reordered]) {
    await project({ "game.ts": source }, async build => {
      const { result, output, report } = await build();
      assert.ok(result.files.length, report);
      packages.push(decodeSetup(await readFile(join(output, "package.bin"))));
    });
  }
  const keyOf = (decoded: ReturnType<typeof decodeSetup>, name: string) => decoded.keys.find(key => key.name === name)?.key;
  for (const name of ["team", "season", "found"]) {
    assert.equal(keyOf(packages[0], name), stableSetupKey(name));
    assert.equal(keyOf(packages[1], name), stableSetupKey(name));
    assert.ok(stableSetupKey(name) >= 0x8000_0000);
  }
  // A game with a partial root publishes nothing: its state carrier carries the environment.
  assert.deepEqual(packages[0].published, []);
  // Keys are sorted by value, so adding a key never renumbers another.
  assert.deepEqual(packages[0].keys.map(key => key.key), [...packages[0].keys.map(key => key.key)].sort((a, b) => a - b));
  const team = packages[0].keys.find(key => key.name === "team")!;
  assert.deepEqual(team, { key: stableSetupKey("team"), name: "team", kind: 0, min: 0, max: 3,
    labels: [{ label: "red", value: 0 }, { label: "blue", value: 1 }] });
  assert.deepEqual(packages[1].keys.find(key => key.name === "team"), team);

  // Required keys: the game's, then a class's own.
  const required = (decoded: ReturnType<typeof decodeSetup>, name: string) =>
    decoded.classes.find(item => item.name === name)!.required.map(index => decoded.keys[index].name).sort();
  assert.deepEqual(required(packages[0], "game"), ["found", "season"]);
  assert.deepEqual(required(packages[0], "player"), ["season", "team"]);
  assert.deepEqual(packages[0].classes.map(item => [item.name, item.flags]), [["player", 2], ["game", 3]]);
  // Environment initializers: [code, kind, a, b], sorted by code. The game is class 2.
  assert.deepEqual(packages[0].environment.map(item => [item.code, item.kind, item.a, item.b]), [
    [0x2_0002, 2, stableSetupKey("found"), 0],
    [0x2_0003, 1, 1, 3],
  ]);
  // The generated logic reads stable keys and takes environment values from the session.
  const player = packages[0].classes[0].logic;
  assert.match(player, new RegExp(`api\\.field\\(\\[1,0,3,2,${stableSetupKey("team")},`));
  assert.match(packages[0].classes[1].logic, /api\.target\(\[0,0,4294967295,2,\d+,0,131074,1,0,4,0,0\], 2, 1, false\)/);
});

test("colliding setup keys are rejected with a request to rename", async () => {
  await project({ "game.ts": twoClasses + `export default definePackage({ root: "partial", classes: [player] });` }, async build => {
    const { result, report } = await build({ setupKeyHash: () => 7 });
    assert.deepEqual(result.files, []);
    assert.match(report, /error GAME1003: Setup keys "found" and "season" both hash to 0x80000007; rename one of them/);
  });
});

test("a key's range is the intersection of its fields; kind conflicts and empty ranges are errors", async () => {
  const cases: [string[], RegExp | [number, number]][] = [
    [["setup.number({ min: 0, max: 10 })", "setup.number({ min: 5, max: 20 })"], [5, 10]],
    [["setup.number({ min: 0, max: 4 })", "setup.number({ min: 5, max: 20 })"],
      /Setup key "level" has no value allowed by every field using it: 0 to 4 \(game\.ts:\d+\), 5 to 20 \(game\.ts:\d+\)/],
    [["setup.number()", "setup.Flag()"], /Setup key "level" is used as both a number and a flag/],
    [["setup.number()", "setup.number({ min: 0, max: 1 }, { values: { x: 0 } })"], [0, 1]],
    [["setup.number({ min: 0, max: 1 }, { values: { high: 9 } })"],
      /Setup label "high" must be a literal value from 0 through 1/],
    [["setup.number({ min: 0, max: 10 }, { values: { high: 9 } })", "setup.number({ min: 0, max: 5 })"],
      /Setup label "high" is outside 0 through 5/],
    [["setup.Flag()"], [0, 1]],
  ];
  for (const [fields, expected] of cases) {
    const source = `const player = deviceClass({ name: "player", params: { level: ${fields[0]} } });
      const other = deviceClass({ name: "other", params: { ${fields[1] ? `level: ${fields[1]}` : ""} } });
      export default definePackage({ classes: [player, other] });`;
    await project({ "game.ts": source }, async build => {
      const { result, output, report } = await build();
      if (expected instanceof RegExp) {
        assert.match(report, expected);
        assert.deepEqual(result.files, []);
      } else {
        assert.ok(result.files.length, report);
        const [level] = decodeSetup(await readFile(join(output, "package.bin"))).keys;
        assert.deepEqual([level.min, level.max], expected);
        assert.equal(/warning GAME1023: Setup key "level" is read with two ranges, 5 to 20 \(game\.ts:3\) and 0 to 10 \(game\.ts:2\)/.test(report),
          fields[1]?.includes("20") ?? false, report);
      }
    });
  }
});

const adapterGame = twoClasses + `export default definePackage({
  root: "partial", classes: [player],
  adapters: { player: { "esp32-badge": "./adapters/badge.ts", generic: "./adapters/host.js" } },
});`;
const badge = `
  import { defineAdapter } from ${JSON.stringify(authoring)};
  import type { player } from "../game.js";
  import { label } from "./label.js";
  import { pad } from "tet-test-dep";
  defineAdapter<typeof player>(game => ({
    on: {
      "score:4": () => game.events.score(4),
      find: () => game.events.find(),
    },
    render(_event, api) {
      const team: number = game.params.team.get();
      api.text(\`\${game.paused.get() ? "paused " : ""}\${label(team)} \${pad(game.state.local.points.get())}\`);
    },
  }));
`;
const dependencies: Files = {
  "adapters/label.ts": `export const label = (team: number): string => ["red", "blue"][team] ?? "?";\n`,
  "adapters/host.js": `(function (n) { n.adapter(function () { return []; }); n.renderer(function (event, api) { api.text("host"); }); })(__mjaculusModules["tet-bayou"]);\n`,
  "node_modules/tet-test-dep/package.json": '{"name":"tet-test-dep","type":"module","main":"index.js","types":"index.d.ts"}',
  "node_modules/tet-test-dep/index.js": "export const pad = (value) => { let text = String(value); while (text.length < 3) text = ' ' + text; return text; };\n",
  "node_modules/tet-test-dep/index.d.ts": "export declare function pad(value: number): string;\n",
};

test("a device adapter with dependencies bundles into one probed ES5 script per (class, device type)", async () => {
  await project({ "game.ts": adapterGame, "adapters/badge.ts": badge, ...dependencies }, async build => {
    const { result, output, report } = await build();
    assert.ok(result.files.length, report);
    assert.deepEqual((await readdir(output)).sort(),
      ["adapter-player-esp32-badge.js", "adapter-player-generic.js", "class-1.js", "class-2.js", "names.txt", "package.bin"]);
    const decoded = decodeSetup(await readFile(join(output, "package.bin")));
    // Sorted by (class index, device type bytes); logic is stored once per class.
    assert.deepEqual(decoded.adapters.map(item => [item.classIndex, item.deviceType]), [[0, "esp32-badge"], [0, "generic"]]);
    assert.doesNotMatch(decoded.classes[0].logic, /adapter|renderer/);
    const code = decoded.adapters[0].code;
    assert.equal(code, await readFile(join(output, "adapter-player-esp32-badge.js"), "utf8"));
    assert.deepEqual(es5Violations(code), []);
    assert.doesNotThrow(() => new Script(code));
    // The environment's monotonic fields are named for the adapter to read (`game.environment`); nothing else leaks.
    assert.doesNotMatch(code, /\b(DeviceClass|definePackage|season)\b/);
    // Module comments are relative to the device adapter, so the bytes do not depend on the checkout location.
    assert.ok(!code.includes(dirname(output)), "the bundle names no absolute path");

    let on: Record<string, () => number[]> = {};
    let render: (event: object, api: object, ctx: object, dt: number) => unknown = () => undefined;
    const state = [0, 1, 42];
    runInNewContext(code, { __mjaculusModules: { "tet-bayou": {
      adapter(handlers: typeof on) { on = handlers; },
      renderer(callback: typeof render) { render = callback; },
      game: (text: string) => gameOf(text, { read: index => state[index], gameTime: () => 0, paused: () => true }),
    } } });
    // Arrays come from the vm realm; compare their elements.
    assert.deepEqual(Array.from(on["score:4"]()), [2, 4]);
    assert.deepEqual(Array.from(on.find()), [1]);
    let shown = "";
    assert.equal(render({ kind: "changed" }, { text: (text: string) => { shown = text; } }, {}, 0), undefined);
    assert.equal(shown, "paused blue  42");
  });
});

test("device adapters reject asynchronous code, logic imports, foreign device adapters and unknown events", async () => {
  const cases: [string, Files, RegExp][] = [
    ["async", { "adapters/badge.ts": badge.replace("on: {", "on: { x() { void (async () => 1)(); },") },
      /An async function is unsupported: mQuickJS runs device adapters synchronously/],
    ["Promise", { "adapters/badge.ts": badge.replace("on: {", "on: { x() { void Promise.resolve(); },") }, /Promise is unsupported/],
    ["generator", { "adapters/badge.ts": badge + "export function* steps() { yield 1; }\n" }, /A generator is unsupported/],
    ["import()", { "adapters/badge.ts": badge + `export const later = () => import("./label.js");\n` }, /Dynamic import\(\) is unsupported/],
    ["top-level await", { "adapters/badge.ts": badge + "await 0;\n" }, /await is unsupported/],
    ["logic", { "adapters/badge.ts": badge.replace("import type { player }", "import { player }") + "player.on('again', player.state.local.points.add(1) as never);\n" },
      /declares game logic; device adapters may only "import type" from it/],
    ["foreign", { "game.ts": adapterGame.replace(`player: {`, `game: { generic: "./adapters/game.ts" }, player: {`),
      "adapters/game.ts": `import "./badge.js";\n` }, /is the device adapter of class "player"; import shared helpers instead/],
    ["unknown event", { "adapters/badge.ts": badge.replace("game.events.find()", "game.events.lose()") }, /Class "player" has no event "lose"/],
    ["types", { "adapters/badge.ts": badge.replace("game.state.local.points.get()", "game.params.points.get()") },
      /badge\.ts.*error TS2339: Property 'points' does not exist/],
    ["arity", { "adapters/badge.ts": badge.replace("game.events.find()", "game.events.score()") }, /Event "score" of class "player" takes 1 recorded inputs/],
    ["leftover", { "adapters/badge.ts": badge.replace("on: {", "input: () => undefined, on: {") }, /not assignable to type 'undefined'/],
    ["twice", { "adapters/badge.ts": badge + "defineAdapter(() => ({ on: {}, render: () => {} }));\n" },
      /must register `adapter` and `renderer` once each, `poller` at most once, and call nothing else; it called adapter, renderer, adapter, renderer/],
    ["registration", { "adapters/host.js": `__mjaculusModules["tet-bayou"].field([0]);\n` }, /it called field/],
    ["unknown class", { "game.ts": adapterGame.replace(`player: {`, `ghost: { generic: "./adapters/host.js" }, player: {`) },
      /Device adapters name unknown device class "ghost"/],
    ["empty device type", { "game.ts": adapterGame.replace(`generic:`, `"":`) }, /device type must be 1 through 255 UTF-8 bytes/],
  ];
  for (const [name, files, expected] of cases) {
    await project({ "game.ts": adapterGame, "adapters/badge.ts": badge, ...dependencies, ...files }, async build => {
      const { result, report } = await build();
      assert.match(report, expected, name);
      assert.deepEqual(result.files, [], name);
    });
  }
});

test("command-line device adapters cannot duplicate declared ones or name unknown classes", async () => {
  await project({ "game.ts": adapterGame, "adapters/badge.ts": badge, ...dependencies }, async (build, dir) => {
    // One entry file per class: each bundle carries only its own class tables.
    const adapter = (className: string, deviceType: string) => ({ className, deviceType, path: join(dir, `adapters/${className}-host.js`) });
    await writeFile(join(dir, "adapters/game-host.js"), dependencies["adapters/host.js"]);
    for (const [extra, expected] of [
      [adapter("player", "generic"), /Duplicate device adapter for class "player" on device type "generic"/],
      [adapter("ghost", "generic"), /names unknown device class "ghost"/],
      [adapter("game", ""), /empty device type/],
    ] as const) {
      const { result, report } = await build({ package: { name: "t", revision: 1, adapters: [extra] } });
      assert.match(report, expected);
      assert.deepEqual(result.files, []);
    }
    const { result, output, report } = await build({ package: { name: "t", revision: 1, adapters: [adapter("game", "generic")] } });
    assert.ok(result.files.length, report);
    assert.deepEqual(decodeSetup(await readFile(join(output, "package.bin"))).adapters.map(item => [item.classIndex, item.deviceType]),
      [[0, "esp32-badge"], [0, "generic"], [1, "generic"]]);
  });
});

test("the probe accepts exactly one `adapter` and one `renderer`", () => {
  const binding = `__mjaculusModules["tet-bayou"]`;
  assert.equal(probeAdapter(`${binding}.renderer(function () {}); ${binding}.adapter(function () {});`), undefined);
  assert.match(probeAdapter(`${binding}.adapter(function () {});`) ?? "", /it called adapter\./);
  assert.match(probeAdapter(`${binding}.adapter(1); ${binding}.renderer(function () {});`) ?? "", /must return on, .* and a render function/);
  const tap = `${binding}.adapter({ tap: function () {} }); ${binding}.renderer(function () {});`;
  assert.equal(probeAdapter(tap, 1000, ["tap"]), undefined);
  assert.match(probeAdapter(tap, 1000, ["light"]) ?? "", /has no hardware event "tap": it has light/);
  assert.match(probeAdapter(`throw new Error("boom")`) ?? "", /loading failed: boom/);
  assert.match(probeAdapter(`for (;;) {}`, 50) ?? "", /loading failed/);
});

/** Golden package shared with the C++ decoder tests (test/fixtures/package-golden.hex). */
const goldenPackage: RuntimePackage = {
  name: "golden",
  revision: 7,
  requiredRoot: "full",
  corrections: "liveCorrections",
  keys: [
    { key: stableSetupKey("team"), name: "team", kind: "number", min: 0, max: 3,
      labels: [{ label: "red", value: 0 }, { label: "blue", value: 1 }] },
    { key: stableSetupKey("armed"), name: "armed", kind: "flag", min: 0, max: 1, labels: [] },
  ],
  environment: [
    { code: 0x2_0001, kind: "literal", value: 5 },
    { code: 0x2_0002, kind: "random", min: 1, max: 6 },
    { code: 0x2_0003, kind: "bundle", key: stableSetupKey("armed") },
  ],
  classes: [
    { name: "player", root: false, ownerScoped: true, requiredKeys: [stableSetupKey("team")], logic: "P",
      advertise: { periodMs: 2000, values: [{ code: 0x1_0001, width: 2, min: 3 }] }, listens: [{ classIndex: 0, leaveMs: 8000 }] },
    { name: "root", root: true, ownerScoped: true, requiredKeys: [stableSetupKey("armed"), stableSetupKey("team")], logic: "R" },
  ],
  adapters: [
    { className: "root", deviceType: "generic", code: "r" },
    { className: "player", deviceType: "generic", code: "g" },
    { className: "player", deviceType: "badge", code: "b" },
  ],
  deviceTypes: [{ deviceType: "badge", touch: -45, near: -65, neighborhoodBytes: 4096, transactionBytes: 2048 }],
  published: [{ code: 0x1_0002, width: 1 }, { code: 0x2_0001, width: 4 }, { code: 0x2_0002, width: 4 }],
  invariants: "I",
  schedule: [
    { action: "pause", clock: "gameTime", seconds: 900, prepared: true },
    { action: "send", clock: "after", seconds: 0, key: stableSetupKey("team"), prepared: false },
  ],
};

test("package bytes match the shared golden file", async () => {
  const bytes = Buffer.from(encodeRuntimePackage(goldenPackage));
  if (process.env.TET_UPDATE_GOLDEN) await writeFile(golden, bytes.toString("hex") + "\n");
  assert.equal(bytes.toString("hex"), (await readFile(golden, "utf8")).trim());
  const decoded = decodeSetup(bytes);
  assert.deepEqual(decoded.header, { format: formatVersion, name: "golden", revision: 7, paused: 4, root: 1 });
  // Keys sort by value; required keys are indexes into that order.
  assert.deepEqual(decoded.keys.map(key => key.name), stableSetupKey("armed") < stableSetupKey("team") ? ["armed", "team"] : ["team", "armed"]);
  assert.deepEqual(decoded.classes.map(item => [item.name, item.flags, item.required.map(index => decoded.keys[index].name)]),
    [["player", 2 | 8 | 16, ["team"]], ["root", 3, ["armed", "team"].sort((a, b) => stableSetupKey(a) - stableSetupKey(b))]]);
  assert.deepEqual(decoded.adapters.map(item => [item.classIndex, item.deviceType, item.code]),
    [[0, "badge", "b"], [0, "generic", "g"], [1, "generic", "r"]]);
  assert.deepEqual([decoded.classes[0].advertise, decoded.classes[0].listens, decoded.deviceTypes, decoded.published],
    [goldenPackage.classes[0].advertise, [{ classIndex: 0, leaveMs: 8000 }], goldenPackage.deviceTypes, goldenPackage.published]);
  assert.equal(decoded.expectedHours, 8, "absent, a session is expected to last 8 hours");
  assert.equal(decoded.autoMergeAfter, 120_000, "absent, a merge marked auto applies after two minutes");
  assert.deepEqual(decoded.schedule, [{ action: 1, clock: 0, flags: 1, time: 900 },
    { action: 4, clock: 1, flags: 2, time: stableSetupKey("team") }], "the schedule, last");
});

test("packages over the 64 KiB cache object limit fail the build", () => {
  const base: RuntimePackage = { ...goldenPackage, keys: [], environment: [], adapters: [],
    classes: [{ name: "c", root: false, ownerScoped: true, requiredKeys: [], logic: "" }] };
  const overhead = encodeRuntimePackage(base).length;
  const fill = (size: number) => ({ ...base, classes: [{ ...base.classes[0], logic: "x".repeat(size) }] });
  assert.equal(encodeRuntimePackage(fill(maxPackageSize - overhead)).length, maxPackageSize);
  assert.throws(() => encodeRuntimePackage(fill(maxPackageSize - overhead + 1)), /65537 bytes; the cache limit is 65536 bytes/);
});

test("the build says what takes the package's bytes, and past 64 KiB where and by what", async () => {
  const run = `import { run } from ${JSON.stringify(authoring)};\n`;
  const game = (text: number) => run + `const text = ${JSON.stringify("t".repeat(text))};
export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 100 }, 0) } } });
player.on("read", run(({ local }) => { local.n = text.length % 100; }));
export default definePackage({ root: "partial", classes: [player] });
`;
  await project({ "game.ts": game(100) }, async build => {
    const { result, output, report } = await build();
    assert.ok(result.files.length, report);
    const sizes = result.sizes!;
    assert.equal(sizes.total, (await readFile(join(output, "package.bin"))).length);
    assert.equal(sizes.limit, maxPackageSize);
    // The game's own class, the root, beside the player.
    assert.deepEqual(sizes.classes.map(item => item.name), ["player", "game"]);
    assert.equal(sizes.classes.reduce((sum, item) => sum + item.logic, 0) + sizes.invariants + sizes.rest, sizes.total);
    assert.match(formatSizes(sizes), /^package \d+ of 65536 bytes \(\d+%\)\n  class player: \d+ bytes\n/);
  });
  // Eight classes, each small enough for a device's memory, together past 64 KiB.
  const classes = Array.from({ length: 8 }, (_, i) => `c${i}`);
  const many = run + `const text = ${JSON.stringify("t".repeat(8500))};
${classes.map(name => `export const ${name} = deviceClass({ name: "${name}", state: { local: { n: number({ min: 0, max: 100 }, 0) } } });
${name}.on("read", run(({ local }) => { local.n = text.length % 100; }));`).join("\n")}
export default definePackage({ root: "partial", classes: [${classes.join(", ")}] });
`;
  await project({ "game.ts": many }, async build => {
    const { result, report } = await build();
    assert.deepEqual(result.files, []);
    assert.match(report, /game\.ts\(20,1\): error GAME1005: The package is \d+ bytes, past the 65536 \(64 KiB\) a device caches:\n/);
    assert.match(report, /caches:\n(  class c\d: \d{4} bytes\n){8}  class game: \d+ bytes\n/);
  });
});

test("a helper's error is printed with the calls that led to it", async () => {
  await project({ "game.ts": `export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 100 }, 0) } } });
function reward(name: string, k: number) { player.on(name, player.state.local.n.add(k)); }
reward("mine", 1);
reward("dig", -1);
export default definePackage({ root: "partial", classes: [player] });
` }, async build => {
    const { report } = await build();
    assert.match(report, /game\.ts\(3,\d+\): error GAME1003: [^\n]*\n  [^\n]*game\.ts\(5,1\): Called from here\.\n/);
  });
});

test("the build refuses packages beyond the index capacities a device decodes", () => {
  const device = (name: string, requiredKeys: readonly number[] = []) =>
    ({ name, root: false, ownerScoped: true, requiredKeys, logic: "" });
  const keys = (count: number, labels = 0) => Array.from({ length: count }, (_, i) => ({
    key: 0x8000_0000 + i, name: `k${i}`, kind: "number" as const, min: 0, max: 255,
    labels: Array.from({ length: labels }, (_, value) => ({ label: `v${value}`, value })),
  }));
  const base: RuntimePackage = { ...goldenPackage, keys: [], environment: [], adapters: [], classes: [device("c")] };
  const cases: [string, (n: number) => RuntimePackage, number, RegExp][] = [
    ["keys", n => ({ ...base, keys: keys(n) }), packageLimits.keys, /65 setup keys; a device accepts at most 64/],
    ["labels", n => ({ ...base, keys: keys(Math.ceil(n / 4), 4).map((key, i, all) =>
      i === all.length - 1 && n % 4 ? { ...key, labels: key.labels.slice(0, n % 4) } : key) }),
      packageLimits.labels, /129 setup labels in all; a device accepts at most 128/],
    ["environment", n => ({ ...base, environment: Array.from({ length: n }, (_, i) =>
      ({ code: 0x1_0000 + i, kind: "literal" as const, value: 0 })) }),
      packageLimits.environment, /65 environment fields; a device accepts at most 64/],
    ["classes", n => ({ ...base, classes: Array.from({ length: n }, (_, i) => device(`c${i}`)) }),
      packageLimits.classes, /33 device classes; a device accepts at most 32/],
    ["adapters", n => ({ ...base, adapters: Array.from({ length: n }, (_, i) =>
      ({ className: "c", deviceType: `h${String(i).padStart(3, "0")}`, code: "" })) }),
      packageLimits.adapters, /65 device adapters; a device accepts at most 64/],
  ];
  for (const [what, make, limit, message] of cases) {
    assert.deepEqual(capacityProblems(make(limit)), [], `${limit} ${what} fit`);
    assert.doesNotThrow(() => encodeRuntimePackage(make(limit)), what);
    assert.throws(() => encodeRuntimePackage(make(limit + 1)), message);
  }
  // A class's required keys become one setup entry's values; the key table caps them too.
  const wide = { ...base, keys: keys(65), classes: [device("c", keys(65).map(key => key.key))] };
  assert.deepEqual(capacityProblems(wide), [
    "Package has 65 setup keys; a device accepts at most 64",
    "Package has 65 setup keys required by class c; a device accepts at most 64",
  ]);
});

test("capacity problems are build diagnostics", async () => {
  // A class has at most 32 scalar fields, so 66 keys take three classes.
  const classes = [0, 1, 2].map(c => {
    const fields = Array.from({ length: 22 }, (_, i) => `f${c}_${i}: setup.number()`);
    return `export const c${c} = deviceClass({ name: "c${c}", params: { ${fields.join(", ")} } });`;
  });
  const source = `${classes.join("\n")}\nexport default definePackage({ classes: [c0, c1, c2] });\n`;
  await project({ "game.ts": source }, async build => {
    const { result, report } = await build();
    assert.equal(result.files.length, 0);
    assert.match(report, /66 setup keys; a device accepts at most 64/);
  });
});
