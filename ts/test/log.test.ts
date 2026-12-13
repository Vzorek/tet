import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// A log of records, log(capacity, fields) with time() (docs/state.md#log): records packed into one ring element.

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

async function build(body: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-log-"));
  try {
    await writeFile(join(dir, "game.mts"), `import { all, definePackage, deviceClass, event, log, number, oneOf, ring, time } from ${JSON.stringify(authoring)};
${body}
`);
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({ compilerOptions: { strict: true, module: "NodeNext", target: "ES2022" }, files: ["game.mts"] }));
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"));
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error)
      .map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n"));
    const logic = await Promise.all(result.files.filter(file => /class-\d+\.js$/.test(file)).map(file => readFile(file, "utf8")));
    return { errors, logic: logic.join("\n") };
  } finally { await rm(dir, { recursive: true, force: true }); }
}

test("a record packs its fields from bit 0, the time the event's game second, and a field of an element reads its bits", async () => {
  const built = await build(`
export const player = deviceClass({ name: "player", state: { local: {
  load: number({ min: 0, max: 6 }, 0),
  visits: log(8, { where: { max: 30 }, when: time(), load: { max: 6 }, kind: oneOf(["stay", "hop"] as const) }),
} } });
const { load, visits } = player.state.local;
const tap = player.input("tap", { at: event.u32(0, 30) });
player.on(tap, visits.append({ where: tap.at, load, kind: "hop" })).precondition(all(visits.last().where.isNot(tap.at), visits.last().kind.is(1)));
player.on("stay", visits.append({ where: 3, load: 0, kind: "stay" }));
export default definePackage({ root: "full", classes: [player] });`);
  assert.deepEqual(built.errors, []);
  // 5 + 16 + 3 + 1 bits; where's max is below its all ones, so no bit more: a ring of 25-bit elements.
  assert.match(built.logic, /api\.field\(\[8, 25, 0, 33554430,/);
  assert.match(built.logic, /n\.set\(\d+, n\.capture\(\d+, 0\) \+ Math\.min\(65535, Math\.floor\(n\.eventTime\(\) \/ 1000\)\) \* 32 \+ n\.read\(\d+\) \* 2097152 \+ 1 \* 16777216, 0\)/);
  assert.match(built.logic, /n\.set\(\d+, 3 \+ Math\.min\(65535, Math\.floor\(n\.eventTime\(\) \/ 1000\)\) \* 32, 0\)/, "stay: 0s left out");
  assert.match(built.logic, /\(\(n\.read\(\d+, 2, 0\) >>> 0\) & 31\) !== n\.capture/);
  assert.match(built.logic, /\(\(n\.read\(\d+, 2, 0\) >>> 24\) & 1\) === 1/);
  assert.match(built.logic, /api\.recordTime\(/, "the event records its time");
});

test("a log refuses a record over 32 bits, a value that may not fit its field, and a time given to append", async () => {
  const wide = await build(`
export const player = deviceClass({ name: "player", state: { local: { visits: log(8, { a: { max: 65535 }, b: { max: 65535 }, c: { max: 1 } }) } } });
player.on("go", player.state.local.visits.append({ a: 1, b: 1, c: 1 }));
export default definePackage({ root: "full", classes: [player] });`);
  // 16 + 16 + 1 bits, each of which may be all ones: one bit more.
  assert.match(wide.errors.join("\n"), /at most 32 bits; this one needs 34/);
  const big = await build(`
export const player = deviceClass({ name: "player", state: { local: { n: number({ min: 0, max: 9 }, 0), visits: log(8, { a: { max: 6 } }) } } });
player.on("go", player.state.local.visits.append({ a: player.state.local.n }));
export default definePackage({ root: "full", classes: [player] });`);
  assert.match(big.errors.join("\n"), /The record's a holds at most 6; this may be 9/);
  const stamped = await build(`
export const player = deviceClass({ name: "player", state: { local: { visits: log(8, { a: { max: 6 }, when: time() }) } } });
player.on("go", player.state.local.visits.append({ a: 1, when: 5 } as { a: number }));
export default definePackage({ root: "full", classes: [player] });`);
  assert.match(stamped.errors.join("\n"), /no field "when" to give: its time is the event's/);
  // A container's size is bounded by its capacity, not by its elements' max.
  const sized = await build(`
export const player = deviceClass({ name: "player", state: { local: { taps: ring(8, { max: 3 }), visits: log(8, { n: { max: 3 }, b: { max: 7 } }) } } });
player.on("go", player.state.local.visits.append({ n: player.state.local.taps.size(), b: 2 }));
export default definePackage({ root: "full", classes: [player] });`);
  assert.match(sized.errors.join("\n"), /The record's n holds at most 3; this may be 8/);
});

test("a field of all 32 bits reads back unsigned", async () => {
  const built = await build(`
export const player = deviceClass({ name: "player", state: { local: { visits: log(8, { n: { max: 3000000000 } }) } } });
const { visits } = player.state.local;
player.on("go", visits.append({ n: 3000000000 }));
player.on("again", visits.append({ n: 1 })).precondition(visits.last().n.atLeast(1));
export default definePackage({ root: "full", classes: [player] });`);
  assert.deepEqual(built.errors, []);
  assert.match(built.logic, /\(n\.read\(\d+, 2, 0\) >>> 0\) >= 1/);
  assert.doesNotMatch(built.logic, /& 4294967295/);
  // As the guard reads it: unsigned, where the mask gave a negative number.
  const record = 3000000000;
  assert.equal(record >>> 0, 3000000000);
  assert.ok(((record >>> 0) & 4294967295) < 0);
});
