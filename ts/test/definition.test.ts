import assert from "node:assert/strict";
import { readFile, readdir } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { build } from "esbuild";
import { buildBrowserGame, type BrowserDiagnostic } from "../analysis/browser-game.js";

// What running a game's definition refuses and where it reports it (docs/compiler.md).

const source = fileURLToPath(new URL("../../", import.meta.url));
const libDirectory = join(source, "node_modules/typescript/lib");
const libraries = Object.fromEntries(await Promise.all((await readdir(libDirectory))
  .filter(name => /^lib\..*\.d\.ts$/.test(name)).map(async name => [`/lib/${name}`, await readFile(join(libDirectory, name), "utf8")])));
const authoring = await readFile(join(source, "games/authoring.d.ts"), "utf8");
const model = await readFile(join(source, "verification/model.ts"), "utf8");

const head = `import { definePackage, deviceClass, guards, Flag, number } from "./authoring.js";
export const p = deviceClass({ name: "p", state: { local: { a: number({ min: 0, max: 100 }, 0), b: number({ min: 0, max: 100 }, 0) } } });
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

/** The errors a build reports, in order, each with the source text at its position. */
async function refusals(game: string, files: Record<string, string> = {}): Promise<{ message: string; text: string }[]> {
  const result = await compile(game, files);
  assert.equal(result.packageBytes, undefined);
  return result.diagnostics.filter(item => item.category === "error").map(({ message, file, start, length }) =>
    ({ message, text: (files[file ?? ""] ?? game).slice(start, start! + length!) }));
}

async function builds(game: string, files: Record<string, string> = {}) {
  const result = await compile(game, files);
  assert.deepEqual(result.diagnostics.filter(item => item.category === "error"), []);
  assert.ok(result.packageBytes);
  return result;
}

test("&&, || and ?? between framework values are refused wherever they are written", async () => {
  const cases = {
    "a guard": `p.on("e", p.state.local.a.add(1)).precondition(p.state.local.a.atMost(9) && p.state.local.b.atMost(5));`,
    "a const": `const g = p.state.local.a.atMost(9) && p.state.local.b.atMost(5);\np.on("e", p.state.local.a.add(1)).precondition(g);`,
    "a helper": `function g() { return p.state.local.a.atMost(9) || p.state.local.b.atMost(5); }\np.on("e", p.state.local.a.add(1)).precondition(g());`,
    "an action": `p.on("e", p.state.local.a.add(1) && p.state.local.b.add(1)).precondition(p.state.local.a.atMost(9));`,
    "a callback": `[1].forEach(() => p.on("e", p.state.local.a.add(1) ?? p.state.local.b.add(1)).precondition(p.state.local.a.atMost(9)));`,
    "a guards arm": `p.on("e", guards().when(p.state.local.a.atMost(9) && p.state.local.b.atMost(5), p.state.local.a.add(1)).else([]));`,
    "an encounter's callback": `p.onEnter(p, self => guards().when(p.state.local.a.atMost(9) && p.state.local.b.atMost(5), self.state.local.a.add(1)));`,
    "an arm's action": `p.onLeave(p.near, self => guards().else(p.state.local.a.add(1) || p.state.local.b.add(1)));`,
  };
  for (const [where, body] of Object.entries(cases)) {
    const error = await refused(head + body + tail);
    assert.match(error.message, /^`(&&|\|\||\?\?)` on a test or value of the game is decided once, when the build runs the definition, never on the device\. /, where);
    const operator = error.message.slice(1, error.message.indexOf("`", 1));
    assert.match(error.message, operator === "&&" ? /write all\(a, b\)\.$/ : operator === "||" ? /an arm for each with guards\(\)\.$/ : /never null/, where);
    assert.match(error.text, /^p\.state\.local\.a\.\w+\(\d\) (&&|\|\||\?\?) p\.state\.local\.b\.\w+\(\d\)$/, where);
  }
});

const decided = "A condition on game state is decided on the device, but this is decided once, when the build runs the " +
  "definition: use guards or match.";

test("JavaScript deciding on a framework value is refused wherever it is written", async () => {
  const then = "self.state.local.a.add(1)", otherwise = "self.state.local.b.add(1)";
  // The author's code, and what is refused in it.
  const cases: [string, string][] = [
    [`p.onEnter(q, self => { if (self.state.local.f) return []; return ${then}; });`, "self.state.local.f"],
    [`p.onEnter(q, (self, other) => other.state.open ? ${then} : ${otherwise});`, "other.state.open"],
    [`p.onEnter(q, self => !self.state.local.f ? ${then} : ${otherwise});`, "!self.state.local.f"],
    [`p.onEnter(q, (self, other) => other.id === self.id ? ${then} : ${otherwise});`, "other.id === self.id"],
    [`p.onEnter(q, (self, other) => self.id < other.id ? ${then} : ${otherwise});`, "self.id < other.id"],
    [`p.onEnter(q, self => self.state.local.a === self.state.local.b ? ${then} : ${otherwise});`, "self.state.local.a === self.state.local.b"],
    [`p.onEnter(q, self => { switch (self.state.local.a) { default: return ${then}; } });`, "self.state.local.a"],
    [`p.onEnter(q, self => { switch (1 as any) { case self.state.local.a: return ${then}; default: return ${otherwise}; } });`, "self.state.local.a"],
    [`p.onEnter(q, (self, other) => { const full = other.state.open.atLeast(3); if (full) return guards().when(full, ${then}); return ${otherwise}; });`, "full"],
    [`const low = p.state.local.a.atMost(2);\np.on("x", p.state.local.a.add(1)).precondition(low);\np.onEnter(q, self => !low ? ${then} : ${otherwise});`, "!low"],
    [`p.onEnter(q, (self, other) => other === (q as any) ? ${then} : ${otherwise});`, "other === (q as any)"],
    [`p.onLeave(q, (self, other) => other === (q as any) ? ${then} : ${otherwise});`, "other === (q as any)"],
    [`p.on("x", p.state.local.f ? p.state.local.a.add(1) : p.state.local.b.add(1));`, "p.state.local.f"],
    [`while (p.state.local.a.atLeast(3)) break;`, "p.state.local.a.atLeast(3)"],
    [`do {} while (p.state.local.a.atLeast(3));`, "p.state.local.a.atLeast(3)"],
    [`for (; p.state.local.a.atLeast(3);) break;`, "p.state.local.a.atLeast(3)"],
    [`p.on(\`x${"$"}{p.state.local.a}\`, p.state.local.a.add(1));`, "p.state.local.a"],
    [`function arm(a: Action, extra?: Predicate) { return extra ? guards().when(extra, a) : a; }\np.on("x", arm(p.state.local.a.add(1)));`, "extra"],
  ];
  const start = `import { definePackage, deviceClass, guards, type Action, type Predicate, Flag, number } from "./authoring.js";
export const p = deviceClass({ name: "p", state: { local: { a: number({ min: 0, max: 100 }, 0), b: number({ min: 0, max: 100 }, 0), f: Flag() } } });
export const q = deviceClass({ name: "q", state: { neighborhood: { open: number({ min: 0, max: 9 }, 0) } } });
`;
  const end = `\nexport default definePackage({ root: "partial", classes: [p, q] });\n`;
  for (const [body, text] of cases) {
    const error = await refused(start + body + end);
    assert.equal(error.message, decided, body);
    assert.equal(error.text, text, body);
  }
  // Whether a helper was given a value, and a choice on an ordinary value, are decided in the build.
  await builds(`${start}function arm(a: Action, extra?: Predicate) { return extra === undefined ? a : null !== extra ? guards().when(extra, a) : a; }
const hard: boolean = [1].length === 1;
p.on("x", arm(p.state.local.a.add(1)));
p.on("y", arm(p.state.local.a.add(1), p.state.local.a.atMost(9)));
p.onEnter(q, (self, other) => hard ? guards().when(other.state.open.atLeast(1), ${then}) : ${otherwise});${end}`);
});

test("a framework value the types do not show is refused where the run decides on it", async () => {
  const rich = `const rich: any = p.state.local.a.atLeast(50);\np.on("x", p.state.local.a.add(1)).precondition(rich);\n`;
  // The author's code, and what is refused in it.
  const cases: [string, string][] = [
    [`${rich}if (rich) p.on("y", p.state.local.a.add(1));`, "rich"],
    [`${rich}p.on("y", !rich ? p.state.local.a.add(1) : p.state.local.b.add(1));`, "rich"],
    [`${rich}p.on(rich || "y", p.state.local.a.add(1));`, "rich"],
    [`function either<T>(test: T, a: () => void) { if (test) a(); }\n${rich}either(rich, () => p.on("y", p.state.local.a.add(1)));`, "test"],
    [`const held: unknown = p.state.local.a.atLeast(50);\nif (held) p.on("y", p.state.local.a.add(1));\np.on("x", p.state.local.a.add(1)).precondition(p.state.local.a.atLeast(50));`, "held"],
    [`${rich}try { if (rich) p.on("y", p.state.local.a.add(1)); } catch {}`, "rich"],
    [`${rich}p.on([rich].filter(Boolean).length ? "y" : "z", p.state.local.a.add(1));`, "[rich].filter(Boolean)"],
  ];
  const start = head;
  for (const [body, text] of cases) {
    const error = await refused(start + body + tail);
    assert.equal(error.message, decided, body);
    assert.equal(error.text, text, body);
  }
  // Compared or turned into a string, as the run converts it.
  for (const body of [`${rich}p.on(rich < 3 ? "y" : "z", p.state.local.a.add(1));`, `${rich}p.on(\`y${"$"}{rich}\`, p.state.local.a.add(1));`]) {
    assert.equal((await refused(start + body + tail)).message, decided, body);
  }
  // The caller of a helper that decides.
  const generic = start + cases[3][0] + tail;
  const error = await refused(generic);
  assert.deepEqual(error.related?.map(item => generic.slice(item.start, item.start! + item.length!)),
    [`either(rich, () => p.on("y", p.state.local.a.add(1)))`]);
  // An ordinary value typed any is no framework value.
  await builds(`${head}const many: any = 2;\nif (many) p.on("y", p.state.local.a.add(1));\np.on("x", [many].filter(Boolean).length ? p.state.local.a.add(1) : p.state.local.b.add(1));${tail}`);
});

test("comparing device classes chooses between declarations, in the build", async () => {
  await builds(`import { definePackage, deviceClass, number } from "./authoring.js";
export const player = deviceClass({ name: "player", state: { local: { gold: number({ min: 0, max: 100 }, 10) } } });
export const shop = deviceClass({ name: "shop", state: { local: { gold: number({ min: 0, max: 100 }, 10) } } });
for (const cls of [player, shop]) cls.on("dig", cls.state.local.gold.add(cls === shop ? 2 : 1));
export default definePackage({ root: "partial", classes: [player, shop] });
`);
});

test("a build reports every mistake of a step, each where it is written", async () => {
  const errors = async (game: string) => {
    const result = await compile(game);
    assert.equal(result.packageBytes, undefined);
    return result.diagnostics.filter(item => item.category === "error")
      .map(item => [item.message, game.slice(item.start, item.start! + item.length!)]);
  };
  // Fields of two classes and an option of the package.
  const fields = `import { definePackage, deviceClass, number } from "./authoring.js";
export const p = deviceClass({ name: "p", state: { local: { a: number({ min: 0, max: 100 }, 200), b: number({ min: 5, max: 1 }, 0) } } });
export const q = deviceClass({ name: "q", state: { local: { c: number({ min: 0, max: 9 }, 10) } } });
p.on("e", p.state.local.a.add(1));
q.on("e", q.state.local.c.add(1));
export default definePackage({ root: "partial", expectedHours: 0, classes: [p, q] });
`;
  assert.deepEqual(await errors(fields), [
    ["Package expectedHours must be a whole number of hours from 1 to 255.", "0"],
    ["The initial field value is 200, outside 0 through 100: it must be a literal integer from 0 through 100.", "200"],
    ["The integer codec maximum is 1, outside 5 through 4294967295: it must be a literal integer from 5 through 4294967295.", "1"],
    ["The initial field value is 10, outside 0 through 9: it must be a literal integer from 0 through 9.", "10"],
  ]);
  // Rules of one class, each read on its own; the next step waits for them.
  const rules = head + `p.on("e", p.state.local.a.add(1)).precondition(p.state.local.a.atLeast(1)).precondition(p.state.local.a.atLeast(2));
p.on("f", p.state.local.a.add(1));
p.on("f", p.state.local.b.add(1));
p.every(10, p.state.local.a.add(1));` + tail;
  const found = await errors(rules);
  assert.equal(found.length, 3, JSON.stringify(found));
  // Conditions on framework values, each one.
  const conditions = await errors(head + `const g = p.state.local.a.atMost(9) && p.state.local.b.atMost(5);
const h = p.state.local.a.atMost(9) || p.state.local.b.atMost(5);
p.on("e", p.state.local.a.add(1)).precondition(g);
p.on("f", p.state.local.a.add(1)).precondition(h);` + tail);
  assert.deepEqual(conditions.map(([message]) => message), [
    "`&&` on a test or value of the game is decided once, when the build runs the definition, never on the device. For a rule that needs both tests, write all(a, b).",
    "`||` on a test or value of the game is decided once, when the build runs the definition, never on the device. For a rule that runs when either test holds, give it an arm for each with guards().",
  ]);
});

test("an encounter's callback: what it makes and drops, returns wrong or throws is reported inside it", async () => {
  const cases: [string, string, RegExp][] = [
    ["p.onEnter(p, self => { self.state.local.b.add(1); return self.state.local.a.add(1); });", "self.state.local.b.add(1)", /not part of any event/],
    ["p.onEnter(p.near, self => guards().when(self.state.local.a.atMost(9), 5 as any));", "5 as any", /An action must be/],
    ["p.onEnter(p, self => undefined as any);", "undefined as any", /An action must be/],
    ["p.onEnter(p, self => (self as any).missing());", "(self as any).missing()", /missing is not a function/],
    // Thrown by the callback itself, whoever catches what registering it throws.
    ["try { p.onEnter(p, () => (p as any).missing()); } catch {}", "(p as any).missing()", /missing is not a function/],
    // No stack: the encounter.
    ["p.onEnter(p, () => { throw 5; });", "p.onEnter(p, () => { throw 5; })", /^Running the game definition failed: 5 \(this function runs once, in the build/],
    // One return, however deep, is the action; of several, any may be.
    ["p.onEnter(p, self => { { return 7 as any; } });", "7 as any", /An action must be/],
    ["p.onEnter(p, self => { const no = () => { return 1; }; void no; return 7 as any; });", "7 as any", /An action must be/],
    ["const k: number = 1;\np.onEnter(p, self => { if (k === 1) { return 7 as any; } return self.state.local.a.add(1); });",
      "self => { if (k === 1) { return 7 as any; } return self.state.local.a.add(1); }", /An action must be/],
  ];
  for (const [body, text, message] of cases) {
    const error = await refused(head + body + tail);
    assert.match(error.message, message, body);
    assert.equal(error.text, text, body);
  }
  // A callback by name, with a block body, is the same encounter.
  await builds(`${head}const meet = (self: typeof p) => { return guards().when(self.state.local.a.atMost(9), self.state.local.a.add(1)); };
p.onEnter(p.near, meet);${tail}`);
});

test("a problem in a callback says which call registered the encounter", async () => {
  for (const [action, text, message] of [["self.state.local.a.add(k)", "k", /must be a literal integer/],
    ["(k < 0 ? (self as any).missing() : self.state.local.a.add(k))", "(self as any).missing()", /missing is not a function/]] as const) {
    const game = head + `function meet(name: "near" | "far", k: number) { p.onEnter(p[name], self => ${action}); }\n` +
      `meet("near", 1);\nmeet("far", -1);` + tail;
    const error = await refused(game);
    assert.match(error.message, message);
    assert.equal(error.text, text);
    const related = error.related!.map(item => game.slice(item.start, item.start! + item.length!));
    assert.equal(related.length, 2);
    assert.match(related[0], /^p\.onEnter\(p\[name\]/);
    assert.equal(related[1], `meet("far", -1)`);
  }
});

test("an encounter's callback runs once, after the definition", async () => {
  // Constants below the onEnter have their values: the build is the one with them above it.
  const body = [`p.onEnter(p, self => hard ? guards().when(low, self.state.local.a.set(n)) : self.state.local.b.set(n));`,
    `const hard = true as boolean, n = 5;\nconst low = p.state.local.b.atMost(1);`];
  const above = await builds(head + body.join("\n") + tail), below = await builds(head + body.reverse().join("\n") + tail);
  assert.deepEqual(above.packageBytes, below.packageBytes);
  // A callback that ran twice would leave the first run's action unused.
  await builds(head + `const steps: any[] = [];
p.onEnter(p, self => { steps.push(self.state.local.a.add(1)); if (steps.length > 1) throw new Error("twice"); return steps; });
if (steps.length) throw new Error("early");` + tail);
});

test("a constant read before its declaration is refused, not undefined", async () => {
  const error = await refused(head + `const g = guard();
const low = true as boolean;
function guard() { return low ? p.state.local.a.atMost(1) : p.state.local.b.atMost(1); }
p.on("e", p.state.local.a.add(1)).precondition(g);` + tail);
  assert.match(error.message, /^Running the game definition failed: .*before initialization/);
  assert.equal(error.line, 5);
  const classed = await refused(head + `const k = new (make())();\nclass K { n = 1 }\nfunction make() { return K; }\n` +
    `p.on("e", p.state.local.a.add(k.n));` + tail);
  assert.match(classed.message, /before initialization/);
  // What JavaScript allows still runs: an enum, a var, a let set by a function called above it.
  await builds(head + `enum Mode { low = 2, high }\nvar later: any;\nset();\nfunction set() { later = 3; }\nlet last = 1;
class Step { static one = 1; static two = Step.one + 1; }
p.on("e", p.state.local.a.add(Mode.high + later + last + Step.two));` + tail);
});

test("an encounter's callback declares nothing", async () => {
  const cases: [string, string, string][] = [
    [`self.on("in", self.state.local.a.add(1))`, "on", `self.on("in", self.state.local.a.add(1))`],
    [`self.onEnter(p.near, meet)`, "onEnter", "self.onEnter(p.near, meet)"],
    [`deviceClass({ name: "r", state: {} })`, "deviceClass", `deviceClass({ name: "r", state: {} })`],
  ];
  for (const [body, name, text] of cases) {
    const error = await refused(head + `function meet(self: typeof p) { ${body}; return self.state.local.b.add(1); }\np.onEnter(p, meet);` + tail);
    assert.equal(error.message, `${name} declares a part of the game, and an encounter's callback only returns the encounter's ` +
      "action: call it outside the callback.");
    assert.equal(error.text, text);
  }
});

test("a choice between framework values through a const builds as the value the definition chose", async () => {
  await builds(head + `const hard = true;\nconst g = hard ? p.state.local.a.atMost(9) : p.state.local.b.atMost(5);\n` +
    `p.on("e", p.state.local.a.add(1)).precondition(g);` + tail);
  const error = await refused(head + `const hard = true;\np.on("e", p.state.local.a.add(1)).precondition(hard ? p.state.local.a.atMost(9) : p.state.local.b.atMost(5));` + tail);
  assert.match(error.message, /^`\?:` written as a guard is decided once, when the build runs the definition, never on the device\. To test on the device, give the rule an arm for each with guards\(\); to choose when building, make the choice a const\.$/);
});

test("an action or predicate nothing declared uses is refused where it was made", async () => {
  const action = await refused(head + `p.on("e", p.state.local.a.add(1));\np.state.local.b.add(1);` + tail);
  assert.match(action.message, /^This action is not part of any event/);
  assert.equal(action.text, "p.state.local.b.add(1)");
  const predicate = await refused(head + `const unused = p.state.local.b.atLeast(2);\np.on("e", p.state.local.a.add(1));` + tail);
  assert.match(predicate.message, /^This predicate is not part of any event/);
  assert.equal(predicate.text, "p.state.local.b.atLeast(2)");
});

test("each action and predicate nothing uses is refused, and what one is made of only with it", async () => {
  const errors = await refusals(head + `const one = p.state.local.b.atLeast(2);
const two = p.state.local.b.atLeast(2);
const chain = guards().when(p.state.local.b.atLeast(3), p.state.local.b.add(1)).else(p.state.local.b.add(2));
p.on("e", p.state.local.a.add(1));` + tail);
  assert.deepEqual(errors.map(item => item.message.slice(0, 45)), ["This predicate is not part of any event, reac",
    "This predicate is not part of any event, reac", "This action is not part of any event, reactio"]);
  assert.deepEqual(errors.map(item => item.text), ["p.state.local.b.atLeast(2)", "p.state.local.b.atLeast(2)",
    "guards().when(p.state.local.b.atLeast(3), p.state.local.b.add(1)).else(p.state.local.b.add(2))"]);
});

test("an exported action or predicate nothing uses is refused also beside a setup, which is given the game's module", async () => {
  const setup = `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";
const setup = createSetup(rules, { number: 1, name: "s" });
setup.materialize(rules.p).linkByName("D0", {});
export default setup;
`;
  const game = (used: string) => head + `export const high = p.state.local.b.atLeast(2);
export const more = p.state.local.b.add(1);
p.on("e", p.state.local.a.add(1))${used};` + tail;
  assert.deepEqual((await refusals(game(""), { "/setup.ts": setup })).map(item => item.text),
    ["p.state.local.b.atLeast(2)", "p.state.local.b.add(1)"]);
  assert.deepEqual((await refusals(game(".precondition(high)"), { "/setup.ts": setup })).map(item => item.text),
    ["p.state.local.b.add(1)"]);
});

test("a refused rule hides no other error, and no error follows from it", async () => {
  const add = "p.state.local.a.add(1)";
  const duplicate = `p.on("e", ${add});\np.on("e", p.state.local.b.add(1));\n`;
  const idle = `const idle = p.timer("idle");\np.on(idle, ${add});\n`;
  const said = async (body: string, files = {}) => (await refusals(head.replace("guards,", "guards, run, seconds, transaction, defineGame, Bounded,") + body + tail, files))
    .map(item => item.message.split(/[:,.] /)[0]).sort();
  const twice = 'Duplicate event "e"', nothing = 'Nothing starts the timer "idle"';
  assert.deepEqual(await said(duplicate + idle), [twice, nothing]);
  // Started by the refused rule alone, or maybe by a callback that takes the api.
  assert.deepEqual(await said(`p.on("e", ${add});\nconst idle = p.timer("idle");\np.on("e", idle.start(seconds(5)));\np.on(idle, ${add});\n`), [twice]);
  assert.deepEqual(await said(`${duplicate}${idle}p.on("f", run(({ api }) => { api.timers.idle.start(5000); }));\n`), [twice]);
  assert.deepEqual(await said(`${duplicate}${idle}p.on("f", run(({ local }) => { local.a += 1; }));\n`), [twice, nothing]);
  // The timer's own rule is refused: what starts it is right, and that nothing does is an error too.
  const wrong = `const idle = p.timer("idle");\np.on(idle, p.state.local.a.add(-1));\n`;
  const amount = (await said(`${wrong}p.on("e", idle.start(seconds(5)));\n`));
  assert.equal(amount.length, 1);
  assert.deepEqual(await said(wrong), [...amount, nothing].sort());
  // A response that is refused, beside a rule that is, and what a partial root cannot have.
  const bad = `p.on("buy", transaction({ onPart: "assumeFailed" }).request(p.state.local.a.subtract(1))
  .response([p.state.local.b.add(1), p.state.local.b.add(-1)])).precondition(p.near);\n`;
  assert.deepEqual(await said(duplicate + bad), [...amount, twice].sort());
  assert.deepEqual(await said(`const game = defineGame({ state: { global: { hp: Bounded({ min: 0, max: 9 }, 9) } } });
${duplicate}p.on("f", ${add}).precondition(game.state.global.hp.atMost(3));\n`),
    [twice, 'A game with a partial root cannot have Bounded "hp" of the game'].sort());
});

test("an invariant's function from a let is refused: the root would run its declaration's text", async () => {
  const invariant = (declaration: string) => `import { definePackage, deviceClass, Flag, number } from "./authoring.js";
export const p = deviceClass({ name: "p", state: { local: { a: number({ min: 0, max: 100 }, 0) } } });
p.on("e", p.state.local.a.add(1));
${declaration}
p.invariant("small", check);
export default definePackage({ classes: [p] });
`;
  const error = await refused(invariant(`let check = (s: { a: number }) => s.a <= 5;\ncheck = s => s.a <= 1000;`));
  assert.match(error.message, /must be written where the invariant is declared, or as a const/);
  assert.equal(error.text, "check");
  await builds(invariant(`const check = (s: { a: number }) => s.a <= 5;`));
});

test("a definition cannot read the clock or randomness", async () => {
  const cases = {
    "Math.random()": `p.state.local.a.add(1 + Math.floor(Math.random() * 3))`,
    "Date.now()": `p.state.local.a.add(Date.now() % 2)`,
    "new Date()": `p.state.local.a.add(new Date().getSeconds())`,
  };
  for (const [what, action] of Object.entries(cases)) {
    const error = await refused(head + `p.on("e", \n  ${action});` + tail);
    assert.equal(error.message, `Running the game definition failed: a game definition must be deterministic: it cannot use ${what}.`);
    assert.equal(error.line, 4, what);
  }
  await builds(head + `p.on("e", p.state.local.a.add(new Date(2026, 0, 2).getDate() + Math.max(0, 1)));` + tail);
});

test("a definition cannot read the machine: its environment, time zone or language", async () => {
  const cases = {
    "process.env": `process.env.HOME.length`,
    "globalThis.Deno": `(globalThis as any).Deno.env.get("HOME").length`,
    "toLocaleString()": `(1234.5).toLocaleString().length`,
    "a date read from a string, in the machine's time zone": `new Date("2026-01-02T10:00").getDate()`,
    "Intl.DateTimeFormat": `Intl.DateTimeFormat().resolvedOptions().timeZone.length`,
  };
  for (const [what, value] of Object.entries(cases)) {
    const error = await refused(head + `p.on("e", \n  p.state.local.a.add(${value} % 50));\ndeclare const process: any;` + tail);
    assert.equal(error.message, `Running the game definition failed: a game definition must be deterministic: it cannot use ${what}.`);
    assert.equal(error.line, 4, what);
  }
  const shadowed = await refused(head + `p.on("e", \n  p.state.local.a.add((globalThis as any).process.env.HOME.length));` + tail);
  assert.match(shadowed.message, /it cannot use process\.env\.$/);
  // A date from its parts is read in UTC, whatever the machine's time zone: the package is the same in each.
  const game = head + `p.on("e", p.state.local.a.add(new Date(2026, 0, 2, 23).getHours() + new Date(0).getTimezoneOffset()));` + tail;
  const zone = process.env.TZ;
  try {
    const packages = [];
    for (const tz of ["UTC", "Asia/Kolkata", "America/Los_Angeles"]) {
      process.env.TZ = tz;
      packages.push(Buffer.from((await builds(game)).packageBytes!).toString("hex"));
    }
    assert.equal(new Set(packages).size, 1);
  } finally {
    if (zone === undefined) delete process.env.TZ; else process.env.TZ = zone;
  }
  assert.equal(typeof (1).toLocaleString(), "string");
});

test("a definition that does not finish is refused at its loop, with the calls that led there", async () => {
  const game = head + `function spin() {\n  while (true) {}\n}\nspin();\np.on("e", p.state.local.a.add(1));` + tail;
  const error = await refused(game);
  assert.match(error.message, /^The game definition does not finish: its loops passed 10000000 times/);
  assert.equal(error.line, 4);
  assert.equal(error.text, "while (true) {}");
  assert.deepEqual(error.related?.map(item => item.line), [6]);
  // Caught, it stays refused; a loop body that is no block is counted too.
  const caught = await refused(head + `let n = 0;\ntry { for (;;) n++; } catch {}\np.on("e", p.state.local.a.add(1));` + tail);
  assert.match(caught.message, /^The game definition does not finish/);
  assert.equal(caught.text, "for (;;) n++;");
  await builds(head + `let n = 0;\nfor (let i = 0; i < 100000; i++) n += i % 2;\np.on("e", p.state.local.a.add(n % 2));` + tail);
});

test("a definition's changes to Error and the built-ins do not outlive it", async () => {
  const limit = Error.stackTraceLimit, prepare = (Error as { prepareStackTrace?: unknown }).prepareStackTrace;
  for (const setting of ["(Error as any).stackTraceLimit = 0;", "(Error as any).prepareStackTrace = () => \"x\";"]) {
    const error = await refused(head + `${setting}\np.on("e", p.state.local.a.add(-1));` + tail);
    assert.match(error.message, /must be a literal integer/);
    assert.equal(error.text, "-1");
    assert.equal(Error.stackTraceLimit, limit);
    assert.equal((Error as { prepareStackTrace?: unknown }).prepareStackTrace, prepare);
  }
  const polluted = await refused(head + `(Object.prototype as any).polluted = 1;\np.on("e", p.state.local.a.add(1));` + tail);
  assert.match(polluted.message, /^The game definition changed Object\.prototype\.polluted: /);
  assert.equal("polluted" in {}, false);
  await builds(head + `p.on("e", p.state.local.a.add(1));` + tail);
});

test("what a definition declares after it returned is refused", async () => {
  const error = await refused(head + `Promise.resolve().then(() => p.on("late", p.state.local.b.add(1)));\n` +
    `p.on("e", p.state.local.a.add(1));` + tail);
  assert.match(error.message, /^The game definition called this after it returned/);
  assert.equal(error.text, "p.state.local.b.add(1)");
});

test("a value given through a const is reported where it is written, a helper's error with its caller", async () => {
  const range = await refused(head + `const opts = { maxMerge: "long" as any };
export const q = deviceClass({ name: "q", state: { local: { n: number({ min: 0, max: 9 }, 0) } } });
q.every(1000, q.state.local.n.add(1), opts);
p.on("e", p.state.local.a.add(1));
export default definePackage({ root: "partial", classes: [p, q] });`);
  assert.match(range.message, /timer duration/);
  assert.equal(range.text, `"long" as any`);

  const game = head + `function mk(name: string, k: number) { p.on(name, p.state.local.a.add(k)); }\nmk("x", 1);\nmk("y", -1);` + tail;
  const helper = await refused(game);
  assert.equal(helper.text, "k");
  assert.deepEqual(helper.related?.map(item => [item.line, game.slice(item.start, item.start! + item.length!)]), [[5, `mk("y", -1)`]]);
});

test("a function that makes a device class makes one class per call", async () => {
  const result = await builds(`import { definePackage, deviceClass, Flag, number } from "./authoring.js";
function counter(name: string, step: number) {
  const c = deviceClass({ name, state: { local: { a: number({ min: 0, max: 100 }, 0) } } });
  c.on("bump", c.state.local.a.add(step)).precondition(c.state.local.a.atMost(100 - step));
  return c;
}
export const x = counter("x", 1), y = counter("y", 2);
export default definePackage({ root: "partial", classes: [x, y] });
`);
  assert.deepEqual(result.metadata?.classes.map(item => item.name), ["x", "y", "game"]);
});

test("a device adapter's file among the roots is not run as part of the definition", async () => {
  const adapter = `import { defineAdapter } from "./authoring.js";
import type { p } from "./game.js";
declare const hardwareOnly: number;
const scale = hardwareOnly + 1;
defineAdapter<typeof p>(game => ({ on: {}, render: (_event, api) => api.text(String(scale)) }));
`;
  const tsconfig = JSON.stringify({ compilerOptions: { strict: true }, include: ["game.ts", "p-generic.ts"] });
  await builds(head + `p.on("e", p.state.local.a.add(1));` + tail, { "/p-generic.ts": adapter, "/tsconfig.json": tsconfig });
});

test("a definition that does not bundle is reported at the import", async () => {
  const game = `import extra from "extra-package";\n` + head + `p.on("e", p.state.local.a.add(extra));` + tail;
  const error = await refused(game, { "/extra.d.ts": `declare module "extra-package" { const value: number; export default value; }`,
    "/tsconfig.json": JSON.stringify({ compilerOptions: { strict: true }, include: ["game.ts", "extra.d.ts"] }) });
  assert.match(error.message, /^The game definition does not bundle: Cannot resolve extra-package/);
  assert.equal(error.line, 1);
  assert.equal(error.text, `"extra-package"`);
});

test("state is declared in groups, each name in one, and a type only in a group that can hold it", async () => {
  const declare = (state: string) => `import { definePackage, deviceClass, Flag, Max, number, ring } from "./authoring.js";
export const p = deviceClass({ name: "p", state: ${state} as any });${tail}`;
  for (const [state, message] of [
    ["{ local: { a: number(0) }, global: { a: number(0) } }", /"a" is in two groups, local and global: a name is in one/],
    ["{ neighborhood: { seen: ring(4, { max: 3 }) } }", /A ring is only in the group local/],
    ["{ local: { best: Max({ min: 0, max: 3 }) } }", /The group local has no Max/],
    ["{ environment: { n: number(0) } }", /Unsupported state property "environment"/],
    ["{ a: number(0) }", /Unknown property "a" in state|state/],
  ] as const) assert.match((await refused(declare(state))).message, message, state);
});
