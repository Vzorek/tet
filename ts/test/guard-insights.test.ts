import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// What the build tells of guards from what Z3 and the counters show (docs/compiler.md#what-the-build-tells-of-rules):
// a guard that always holds (GAME1033) or never does (GAME1020), an arm that never runs proven by Z3 (GAME1020), a
// bounds-only guard that stops its rule (GAME1034), and how often a counter lets the root push (GAME1015).
const imports = `import { definePackage, defineGame, deviceClass, event, all, guards, match, sequence, number } from ${
  JSON.stringify(fileURLToPath(new URL("../../games/authoring.js", import.meta.url)))};\n`;

type Found = { code: number; category: ts.DiagnosticCategory; text: string; at: string };

async function build(source: string): Promise<Found[]> {
  const dir = await mkdtemp(join(tmpdir(), "tet-guard-insights-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "game.ts"), imports + source);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: {
      strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true,
    }, include: ["game.ts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    return result.diagnostics.map(item => ({
      code: item.code, category: item.category, text: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
      at: item.file && item.start !== undefined ? item.file.text.slice(item.start, item.start + item.length!) : "",
    }));
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const of = (found: readonly Found[], code: number) => found.filter(item => item.code === code && item.category !== ts.DiagnosticCategory.Message);
const counter = (fields: string) => `export const player = deviceClass({ name: "player", state: { local: { ${fields} } } });
const s = player.state.local;
`;

test("the build warns of a guard that always holds or never does, at its rule (GAME1033, GAME1020)", async () => {
  const found = await build(`${counter("n: number({ min: 0, max: 100 }, 0), m: number({ min: 0, max: 100 }, 0)")}
player.on("always", s.n.add(1)).precondition(s.n.atLeast(0));
player.on("bounded", s.m.add(1)).precondition(s.m.atMost(100));
player.on("never", s.n.add(1)).precondition(all(s.n.atLeast(60), s.n.atMost(40)));
player.on("sometimes", s.n.add(1)).precondition(s.n.atLeast(50));
player.on("unguarded", s.n.add(1));
export default definePackage({ root: "partial", classes: [player] });\n`);
  assert.deepEqual(of(found, 1033).map(item => [item.at, item.text]), [
    ["s.n.atLeast(0)", 'The condition of "always" always holds: every value in the declared ranges of what it reads meets it. ' +
      "Remove it, or make it test what you meant; a write past a field's bounds stops at the bound by itself."],
    ["s.m.atMost(100)", 'The condition of "bounded" always holds: every value in the declared ranges of what it reads meets it. ' +
      "Remove it, or make it test what you meant; a write past a field's bounds stops at the bound by itself."],
  ]);
  assert.deepEqual(of(found, 1020).map(item => [item.at, item.text]), [
    ["all(s.n.atLeast(60), s.n.atMost(40))", 'The condition of "never" never holds: no value in the declared ranges of what it reads meets it, so it never runs.'],
  ]);
});

test("an arm reported never to run is one Z3 proves never runs (GAME1020)", async () => {
  // A strict chain of eight fields holds for a = 7 … h = 0, which bounds and constants ±1 alone do not find: arm 2 runs,
  // and can hold with arm 3.
  const chain = `${counter(["a", "b", "c", "d", "e", "f", "g", "h", "out"].map(name => `${name}: number({ min: 0, max: 100 }, 0)`).join(", "))}
player.on("g", guards()
  .when(s.out.atLeast(50), s.out.set(1))
  .when(all(s.a.atLeast(s.b), s.b.atLeast(s.c), s.c.atLeast(s.d), s.d.atLeast(s.e), s.e.atLeast(s.f), s.f.atLeast(s.g),
    s.g.atLeast(s.h), s.a.isNot(s.b), s.b.isNot(s.c), s.c.isNot(s.d), s.d.isNot(s.e), s.e.isNot(s.f), s.f.isNot(s.g),
    s.g.isNot(s.h)), s.out.set(2))
  .when(s.out.atLeast(60), s.out.set(3)));
export default definePackage({ root: "partial", classes: [player] });\n`;
  const found = await build(chain);
  assert.deepEqual(of(found, 1020).map(item => [item.at, item.text.replace(/ \[game\.ts:\d+\]/g, "")]), [
    ["s.out.atLeast(60)", "Arm 3 of this guards never runs: the build found no state where it holds and no earlier arm does " +
      "(g(s.out.atLeast(50)); g(all(s.a.atLeast(s.b), s.b.atLeast(s.c), s.c.atLe…)); only the first arm that holds " +
      "runs."],
  ]);
});

const arms = (found: readonly Found[]) => of(found, 1020).map(item => [item.at, item.text.split(":")[0]]);

test("of branches side by side, an arm is reported only when it runs with none of the other's (GAME1020)", async () => {
  const game = (first: string, second: string) => build(`${counter("n: number({ min: 0, max: 100 }, 0), a: number({ min: 0, max: 9 }, 0), b: number({ min: 0, max: 9 }, 0)")}
player.on("e", [${first}, ${second}]);
export default definePackage({ root: "partial", classes: [player] });\n`);
  // Each arm runs, only no two of them in one event.
  assert.deepEqual(arms(await game("guards().when(s.n.atLeast(60), s.a.set(1)).else(s.a.set(2))",
    "guards().when(s.n.atMost(40), s.b.set(1)).else(s.b.set(2))")), []);
  assert.deepEqual(arms(await game("guards().when(s.n.atLeast(60), s.a.set(1))", "guards().when(s.n.atMost(40), s.b.set(1))")), []);
  // One that holds with no arm of the other.
  assert.deepEqual(arms(await game("guards().when(all(s.n.atLeast(60), s.n.atMost(40)), s.a.set(1)).else(s.a.set(2))",
    "guards().when(s.n.atMost(50), s.b.set(1)).else(s.b.set(2))")), [["all(s.n.atLeast(60), s.n.atMost(40))", "The condition of this arm never holds"]]);
});

test("a match in another's else is reported once, by its own numbers (GAME1020)", async () => {
  const game = (inner: string) => build(`${counter("n: number({ min: 0, max: 3 }, 0), a: number({ min: 0, max: 9 }, 0)")}
player.on("e", match(s.n).when(0, s.a.set(1)).when(1, s.a.set(2)).else(${inner}));
export default definePackage({ root: "partial", classes: [player] });\n`);
  assert.deepEqual(arms(await game("match(s.n).when(1, s.a.set(3)).else(s.a.set(4))")), [["1", "Arm 1 of this match never runs"]]);
  // Nothing reaches a whole else: it is the outer match's third arm, named at the word.
  assert.deepEqual(arms(await game("match(s.n).when(2, s.a.set(3)).when(3, s.a.set(4)).else(s.a.set(5))")), [["s.a.set(5)", "Arm 3 of this match never runs"]]);
  assert.deepEqual(arms(await build(`${counter("n: number({ min: 0, max: 1 }, 0), a: number({ min: 0, max: 9 }, 0)")}
player.on("e", match(s.n).when(0, s.a.set(1)).when(1, s.a.set(2)).else(match(s.a).when(1, s.a.set(3)).else(s.a.set(4))));
export default definePackage({ root: "partial", classes: [player] });\n`)), [["else", "Arm 3 of this match never runs"]]);
});

test("a bounds-only guard on a counter that only grows stops its rule (GAME1034)", async () => {
  const found = await build(`${counter(`seen: number({ min: 0, max: 1000 }, 0), first: number({ min: 0, max: 1000 }, 0),
  mixed: number({ min: 0, max: 1000 }, 0), lives: number({ min: 0, max: 3 }, 3)`)}
player.on("see", s.seen.add(1)).precondition(s.seen.atMost(999));
player.on("greet", guards().when(s.first.atMost(2), s.first.add(1)).else(s.mixed.add(1)));
player.on("tally", s.mixed.add(1)).precondition(s.mixed.atMost(999));
player.on("reset", s.mixed.set(0));
player.on("hit", s.lives.subtract(1)).precondition(s.lives.atLeast(1));
export default definePackage({ root: "partial", classes: [player] });\n`);
  // A limit below the bound is the game's own (the first three), a counter set back is no counter, and lives that run
  // out are the point.
  assert.deepEqual(of(found, 1034).map(item => [item.at, item.text]), [
    ["s.seen.atMost(999)", 'Event "see" runs at most 1000 times in a session: it adds 1 to seen, which starts at 0 and only grows ' +
      "(organizer corrections aside), and its guard needs seen at most 999. After that the whole event is refused. A write " +
      "stops at its field's bounds by itself, so the guard is not needed: drop it, and seen stops at 1000."],
  ]);
});

test("a rule that stops only after 10,000 firings or more is told as an information (GAME1034)", async () => {
  const found = await build(`${counter("taps: number({ min: 0, max: 100000 }, 0), rings: number({ min: 0, max: 9999 }, 0)")}
player.on("tap", s.taps.add(1)).precondition(s.taps.atMost(99999));
player.on("ring", s.rings.add(1)).precondition(s.rings.atMost(9998));
export default definePackage({ root: "partial", classes: [player] });\n`);
  const lifetimes = found.filter(item => item.code === 1034).map(item => [item.at, ts.DiagnosticCategory[item.category]]);
  assert.deepEqual(lifetimes.sort(), [
    ["s.rings.atMost(9998)", "Warning"],
    ["s.taps.atMost(99999)", "Message"],
  ]);
});

test("a counter that stops the root's rule bounds how often it pushes (GAME1015)", async () => {
  const root = (rule: string) => `const game = defineGame({ state: { local: { n: number({ min: 0, max: 1000 }, 0) } } });
export const scored = game.timelineEvent("scored", { v: event.u32(0, 4294967295) });
export const req = game.request("req", { v: event.u32(0, 4294967295) });
${rule}
export const player = deviceClass({ name: "player" });
player.on("ask", req.send({ v: 1 }));
export default definePackage({ classes: [player] });\n`;
  const timeline = async (rule: string) => of(await build(root(rule)), 1015).map(item => item.text.replace(/ \[game\.ts:\d+\]/g, ""));
  // At most 200 pushes of 11 bytes: more than the timeline holds.
  assert.deepEqual(await timeline(`game.on(req, sequence(game.state.local.n.add(1), scored.send({ v: req.data.v })))
  .precondition(game.state.local.n.atMost(199));`), ['Timeline event "scored" may be pushed up to 200 times in one session ' +
    "(req runs at most 200 times, as its guard needs n at most 199), 11 bytes each; the timeline holds 1357 bytes, about 123 " +
    "of them: once the timeline is full the root refuses further pushes and the game goes on without them."]);
  // At most 10: they fit.
  assert.deepEqual(await timeline(`game.on(req, sequence(game.state.local.n.add(1), scored.send({ v: req.data.v })))
  .precondition(game.state.local.n.atMost(9));`), []);
  // Only the organizer pushes it, without a bound.
  const organizer = await timeline(`game.on("press", sequence(game.state.local.n.add(1), scored.send({ v: 1 })));
game.on(req, game.state.local.n.add(1));`);
  assert.equal(organizer.length, 1);
  assert.match(organizer[0], /^Timeline event "scored" may be pushed an unbounded number of times in one session \(.+\); once the timeline is full the root refuses further pushes and the game goes on without them\. Only the organizer's inputs push it: about 123 fit\.$/);
});
