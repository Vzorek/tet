import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { buildGame } from "../analysis/game-build.js";

// Container fields of local state (tet/docs/state-layout.md#containers): their layout, the logic the build emits for
// them, and what it refuses.
const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const imports = `import { all, definePackage, deviceClass, event, global, local, sequence } from ${
  JSON.stringify(authoring)};\n`;

async function build(source: string) {
  const dir = await mkdtemp(join(tmpdir(), "tet-containers-"));
  try {
    await writeFile(join(dir, "package.json"), '{"type":"module"}');
    await writeFile(join(dir, "tsconfig.json"), JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    await writeFile(join(dir, "game.ts"), imports + source);
    const result = await buildGame(join(dir, "tsconfig.json"), join(dir, "out"), { resourceLimit: 0 });
    const errors = result.diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error).map(item => ({
      code: item.code, text: ts.flattenDiagnosticMessageText(item.messageText, "\n"),
    }));
    const logic = result.files.length ? await readFile(join(dir, "out", "class-1.js"), "utf8") : "";
    const bytes = result.files.length ? await readFile(join(dir, "out", "package.bin")) : undefined;
    return { errors, logic, bytes };
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

const player = (fields: string, events: string, options = `root: "partial"`) =>
  `export const player = deviceClass({ name: "player", state: { score: local.number({ min: 0, max: 100 }, 0), ${fields} } });\n` +
  `${events}\nexport default definePackage({ ${options}, classes: [player] });\n`;

const fields = `seen: local.ring(4, local.device()), moves: local.stack(3, { max: 14 }),
  slots: local.array(5, { bits: 6, max: 60 }, 7)`;
const p = "player.state";
const events = `const values = { who: event.device(), move: event.u32(0, 14) };
const met = player.input("meet", values), checked = player.input("check", values);
player.on(met, sequence(${p}.seen.append(met.who), ${p}.moves.append(met.move)))
  .precondition(${p}.seen.size().atMost(3));
player.on("undo", sequence(${p}.moves.pop(), ${p}.score.set(${p}.moves.last())))
  .precondition(${p}.moves.last().atLeast(1));
player.on(checked, sequence(${p}.slots.set(4, ${p}.slots.at(1)), ${p}.seen.clear()))
  .precondition(all(${p}.seen.at(0).is(checked.who), ${p}.slots.has(checked.move)));`;

test("containers follow the scalar fields, packed at their element bits, and their rules call the container exports", async () => {
  const { errors, logic } = await build(player(fields, events));
  assert.deepEqual(errors, []);
  // score u8 at 0; then by name: moves 3 × 4 bits in 2 B, seen 4 ids in 24 B, slots 5 × 6 bits in 4 B.
  for (const line of [
    "api.field([3, 4, 0, 14, 0, 1], 1);",
    "api.field([4, 48, 0, 281474976710654, 0, 3], 0);",
    "api.field([5, 6, 0, 60, 7, 27], 2);",
    "if (phase === 0) return n.read(1, 0, 0) <= 3;",
    "n.set(1, n.capture(2, 0), 0);",
    "n.set(0, n.capture(1, 0), 0);",
    "if (phase === 0) return n.read(0, 2, 0) >= 1;",
    "n.set(0, 0, 1);",
    "n.set(0, n.read(0, 2, 0));",
    "if (phase === 0) return n.read(1, 1, 0) === n.capture(2, 0) && n.read(2, 3, n.capture(1, 0));",
    "n.set(2, n.read(2, 1, 1), 3, 4);",
    "n.set(1, 0, 2);",
  ]) assert.ok(logic.includes(line), `${line}\n${logic}`);
  assert.doesNotMatch(logic, /peek|poke|container/);
});

test("a number element is compared for equality and tested as a member of a set given as bits", async () => {
  const { errors, logic } = await build(player(`mask: local.number({ min: 0, max: 0xffff }, 6), moves: local.stack(3, { max: 40 })`,
    `player.on("in", ${p}.score.add(1)).precondition(all(${p}.moves.last().inBits(${p}.mask), ${p}.moves.at(0).is(3)));
player.on("out", ${p}.score.add(1))
  .precondition(all(${p}.moves.last().notInBits(${p}.mask), ${p}.moves.at(0).isNot(${p}.score)));`));
  assert.deepEqual(errors, []);
  for (const line of [
    // An element of 32 or more is in no set: JavaScript's shift would take it modulo 32. The test is written once.
    "function bit(v, m) { return v < 32 && ((m >>> v) & 1) === 1; }",
    "if (phase === 0) return bit(n.read(0, 2, 0), n.read(0)) && n.read(0, 1, 0) === 3;",
    "if (phase === 0) return !bit(n.read(0, 2, 0), n.read(0)) && n.read(0, 1, 0) !== n.read(1);",
  ]) assert.ok(logic.includes(line), `${line}\n${logic}`);
});

test("the build refuses a container element whose range reaches the empty slot, and a merge but under \"always\"", async () => {
  const full = (await build(player(`moves: local.stack(3, { bits: 4, max: 15 })`, "", `root: "partial"`))).errors;
  assert.deepEqual(full.map(item => item.code), [1005]);
  assert.match(full[0].text, /holds at most 14: its all-ones value marks an empty slot/);

  // With no bits, a max of 2^32 - 1 takes the widest 32 bits, whose all-ones value it reaches.
  const widest = (await build(player(`moves: local.stack(3, { max: 4294967295 })`, "", `root: "partial"`))).errors;
  assert.deepEqual(widest.map(item => item.code), [1005]);
  assert.match(widest[0].text, /A 32-bit element holds at most 4294967294/);

  // Under "always" a device class replays in a Bayou history, ABI 1, and its merge may write a container, as any local
  // field.
  const merge = `player.on("push", ${p}.moves.append(1)).precondition(${p}.score.atLeast(0), ${p}.moves.clear());`;
  const always = await build(player(`moves: local.stack(3, { max: 14 })`, merge, `root: "full", remoteReconciliation: "always"`));
  assert.deepEqual(always.errors, []);
  assert.ok(always.logic.includes("api.field([3, 4, 0, 14, 0, 1], 1);") && always.logic.includes("n.set(0, 0, 2);"), always.logic);

  // Under "never" each device is the only writer of its fields: only a test of a shared value takes a merge action.
  const merged = (await build(player(`moves: local.stack(3, { max: 14 }), late: global.number(0)`, merge, `root: "full"`))).errors;
  assert.match(merged[0]?.text ?? "", /The merge of event "push" would never run/);
});

test("a guest class keeps its containers on the card, in its state pages", async () => {
  const source = `export const box = deviceClass({ name: "box", state: { served: local.number(0) } });
export const truck = deviceClass({ name: "truck", guest: true, state: { visits: local.ring(8, local.device()) } });
const host = box.far;
truck.onEnter(box, () => []);
truck.on("visit", truck.state.visits.append(host.id)).precondition(host);
export default definePackage({ root: "full", classes: [box, truck] });\n`;
  const { errors, bytes } = await build(source);
  assert.deepEqual(errors, []);
  const name = bytes!.indexOf(Buffer.from("truck"));
  // Flags (owner scoped, guest), the host mask, then 12 state pages: eight 6-byte ids.
  assert.equal(bytes![name + 5], 0b110);
  assert.equal(bytes![name + 10], 12);
});
