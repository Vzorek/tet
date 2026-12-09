import assert from "node:assert/strict";
import { readFile, readdir } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";
import { buildBrowserGame, type BrowserDiagnostic } from "../analysis/browser-game.js";

// What running a game's definition refuses and where it reports it (tet/docs/game-build.md#running-the-definition).

const source = fileURLToPath(new URL("../../", import.meta.url));
const libDirectory = join(source, "node_modules/typescript/lib");
const libraries = Object.fromEntries(await Promise.all((await readdir(libDirectory))
  .filter(name => /^lib\..*\.d\.ts$/.test(name)).map(async name => [`/lib/${name}`, await readFile(join(libDirectory, name), "utf8")])));
const authoring = await readFile(join(source, "games/authoring.d.ts"), "utf8");
const model = await readFile(join(source, "verification/model.ts"), "utf8");

const head = `import { definePackage, DeviceClass, object, local } from "./authoring.js";
export const p = new DeviceClass("p", { state: object({ a: local.number({ min: 0, max: 100 }, 0), b: local.number({ min: 0, max: 100 }, 0) }) });
`;
const tail = `\nexport default definePackage({ root: "partial", classes: [p] });\n`;

async function compile(game: string, files: Record<string, string> = {}) {
  return buildBrowserGame({ "/authoring.d.ts": authoring, "/verification/model.ts": model, "/game.ts": game, ...files },
    { libraries, name: "definition", revision: 1, platform: { build } });
}

/** The one error a build reports, with the source text at its position. */
async function refused(game: string, files: Record<string, string> = {}): Promise<BrowserDiagnostic & { text: string }> {
  const result = await compile(game, files);
  const errors = result.diagnostics.filter(item => item.category === "error");
  assert.equal(errors.length, 1, JSON.stringify(result.diagnostics));
  assert.equal(result.packageBytes, undefined);
  const error = errors[0];
  const text = files[error.file ?? ""] ?? game;
  return { ...error, text: text.slice(error.start, error.start! + error.length!) };
}

async function builds(game: string, files: Record<string, string> = {}) {
  const result = await compile(game, files);
  assert.deepEqual(result.diagnostics.filter(item => item.category === "error"), []);
  assert.ok(result.packageBytes);
  return result;
}

test("&&, || and ?? between framework values are refused wherever they are written", async () => {
  const cases = {
    "a guard": `p.registerEvent("e", p.state.a.atMost(9) && p.state.b.atMost(5), p.state.a.add(1));`,
    "a const": `const g = p.state.a.atMost(9) && p.state.b.atMost(5);\np.registerEvent("e", g, p.state.a.add(1));`,
    "a helper": `function g() { return p.state.a.atMost(9) || p.state.b.atMost(5); }\np.registerEvent("e", g(), p.state.a.add(1));`,
    "an action": `p.registerEvent("e", p.state.a.atMost(9), p.state.a.add(1) && p.state.b.add(1));`,
    "a callback": `[1].forEach(() => p.registerEvent("e", p.state.a.atMost(9), p.state.a.add(1) ?? p.state.b.add(1)));`,
  };
  for (const [where, body] of Object.entries(cases)) {
    const error = await refused(head + body + tail);
    assert.equal(error.message, "Device classes support only static expressions.", where);
    assert.match(error.text, /^p\.state\.a\.\w+\(\d\) (&&|\|\||\?\?) p\.state\.b\.\w+\(\d\)$/, where);
  }
});

test("a choice between framework values through a const builds as the value the definition chose", async () => {
  await builds(head + `const hard = true;\nconst g = hard ? p.state.a.atMost(9) : p.state.b.atMost(5);\n` +
    `p.registerEvent("e", g, p.state.a.add(1));` + tail);
  const error = await refused(head + `const hard = true;\np.registerEvent("e", hard ? p.state.a.atMost(9) : p.state.b.atMost(5), p.state.a.add(1));` + tail);
  assert.equal(error.message, "Device classes support only static expressions.");
});

test("an action or predicate nothing declared uses is refused where it was made", async () => {
  const action = await refused(head + `p.registerEvent("e", p.state.a.add(1));\np.state.b.add(1);` + tail);
  assert.match(action.message, /^This action is not part of any event/);
  assert.equal(action.text, "p.state.b.add(1)");
  const predicate = await refused(head + `const unused = p.state.b.atLeast(2);\np.registerEvent("e", p.state.a.add(1));` + tail);
  assert.match(predicate.message, /^This predicate is not part of any event/);
  assert.equal(predicate.text, "p.state.b.atLeast(2)");
});

test("an invariant's function from a let is refused: the root would run its declaration's text", async () => {
  const invariant = (declaration: string) => `import { definePackage, DeviceClass, object, local } from "./authoring.js";
export const p = new DeviceClass("p", { state: object({ a: local.number({ min: 0, max: 100 }, 0) }) }, { singleton: true });
p.registerEvent("e", p.state.a.add(1));
${declaration}
p.invariant("small", check);
export default definePackage({ root: "partial", classes: [p] });
`;
  const error = await refused(invariant(`let check = (s: { a: number }) => s.a <= 5;\ncheck = s => s.a <= 1000;`));
  assert.match(error.message, /must be written where the invariant is declared, or as a const/);
  assert.equal(error.text, "check");
  await builds(invariant(`const check = (s: { a: number }) => s.a <= 5;`));
});

test("a definition cannot read the clock or randomness", async () => {
  const cases = {
    "Math.random()": `p.state.a.add(1 + Math.floor(Math.random() * 3))`,
    "Date.now()": `p.state.a.add(Date.now() % 2)`,
    "new Date()": `p.state.a.add(new Date().getSeconds())`,
  };
  for (const [what, action] of Object.entries(cases)) {
    const error = await refused(head + `p.registerEvent("e",\n  ${action});` + tail);
    assert.equal(error.message, `Running the game definition failed: a game definition must be deterministic: it cannot use ${what}.`);
    assert.equal(error.line, 4, what);
  }
  await builds(head + `p.registerEvent("e", p.state.a.add(new Date(2026, 0, 2).getDate() + Math.max(0, 1)));` + tail);
});

test("a definition's changes to Error and the built-ins do not outlive it", async () => {
  const limit = Error.stackTraceLimit, prepare = (Error as { prepareStackTrace?: unknown }).prepareStackTrace;
  for (const setting of ["(Error as any).stackTraceLimit = 0;", "(Error as any).prepareStackTrace = () => \"x\";"]) {
    const error = await refused(head + `${setting}\np.registerEvent("e", p.state.a.add(-1));` + tail);
    assert.match(error.message, /must be a literal integer/);
    assert.equal(error.text, "-1");
    assert.equal(Error.stackTraceLimit, limit);
    assert.equal((Error as { prepareStackTrace?: unknown }).prepareStackTrace, prepare);
  }
  const polluted = await refused(head + `(Object.prototype as any).polluted = 1;\np.registerEvent("e", p.state.a.add(1));` + tail);
  assert.match(polluted.message, /^The game definition changed Object\.prototype\.polluted: /);
  assert.equal("polluted" in {}, false);
  await builds(head + `p.registerEvent("e", p.state.a.add(1));` + tail);
});

test("what a definition declares after it returned is refused", async () => {
  const error = await refused(head + `Promise.resolve().then(() => p.registerEvent("late", p.state.b.add(1)));\n` +
    `p.registerEvent("e", p.state.a.add(1));` + tail);
  assert.match(error.message, /^The game definition called this after it returned/);
  assert.equal(error.text, "p.state.b.add(1)");
});

test("a value given through a const is reported where it is written, a helper's error with its caller", async () => {
  const range = await refused(head + `import { neighbor } from "./authoring.js";
const opts = { range: "farther" as any };
export const q = new DeviceClass("q", { state: object({ n: local.number({ min: 0, max: 9 }, 0) }) });
q.registerEvent("e", neighbor(p, opts), q.state.n.add(1));
p.registerEvent("e", p.state.a.add(1));
export default definePackage({ root: "partial", classes: [p, q] });`);
  assert.match(range.message, /range/);
  assert.equal(range.text, `"farther" as any`);

  const game = head + `function mk(name: string, k: number) { p.registerEvent(name, p.state.a.add(k)); }\nmk("x", 1);\nmk("y", -1);` + tail;
  const helper = await refused(game);
  assert.equal(helper.text, "k");
  assert.deepEqual(helper.related?.map(item => [item.line, game.slice(item.start, item.start! + item.length!)]), [[5, `mk("y", -1)`]]);
});

test("a function that makes a device class makes one class per call", async () => {
  const result = await builds(`import { definePackage, DeviceClass, object, local } from "./authoring.js";
function counter(name: string, step: number) {
  const c = new DeviceClass(name, { state: object({ a: local.number({ min: 0, max: 100 }, 0) }) });
  c.registerEvent("bump", c.state.a.atMost(100 - step), c.state.a.add(step));
  return c;
}
export const x = counter("x", 1), y = counter("y", 2);
export default definePackage({ root: "partial", classes: [x, y] });
`);
  assert.deepEqual(result.metadata?.classes.map(item => item.name), ["x", "y"]);
});

test("a device adapter's file among the roots is not run as part of the definition", async () => {
  const adapter = `import { defineAdapter } from "./authoring.js";
import type { p } from "./game.js";
declare const hardwareOnly: number;
const scale = hardwareOnly + 1;
defineAdapter<typeof p>(game => ({ input: () => undefined, render: () => String(scale) }));
`;
  const tsconfig = JSON.stringify({ compilerOptions: { strict: true }, include: ["game.ts", "p-generic.ts"] });
  await builds(head + `p.registerEvent("e", p.state.a.add(1));` + tail, { "/p-generic.ts": adapter, "/tsconfig.json": tsconfig });
});

test("a definition that does not bundle is reported at the import", async () => {
  const game = `import extra from "extra-package";\n` + head + `p.registerEvent("e", p.state.a.add(extra));` + tail;
  const error = await refused(game, { "/extra.d.ts": `declare module "extra-package" { const value: number; export default value; }`,
    "/tsconfig.json": JSON.stringify({ compilerOptions: { strict: true }, include: ["game.ts", "extra.d.ts"] }) });
  assert.match(error.message, /^The game definition does not bundle: Cannot resolve extra-package/);
  assert.equal(error.line, 1);
  assert.equal(error.text, `"extra-package"`);
});
