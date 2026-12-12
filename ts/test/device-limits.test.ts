import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { deviceLimitProblems, deviceLimits, eventPayloadBytes } from "../analysis/device-limits.js";
import { buildGame } from "../analysis/game-build.js";
import type { GameModel } from "../analysis/game-model.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));
const header = fileURLToPath(new URL("../../../include/bricks/tet/device_limits.hpp", import.meta.url));

test("the build's device limits are the firmware's", async () => {
  const source = await readFile(header, "utf8");
  const constants = new Map([...source.matchAll(/inline constexpr std::size_t (\w+) = (\d+);/g)]
    .map(([, name, value]) => [name, Number(value)]));
  assert.deepEqual({
    fields: constants.get("fields"),
    targets: constants.get("targets"),
    events: constants.get("events"),
    payloadBytes: constants.get("payload_bytes"),
    captures: constants.get("captures"),
    entries: constants.get("entries"),
    gameValues: constants.get("game_values"),
    stateBytes: constants.get("state_bytes"),
    neighborhoodBytes: constants.get("neighborhood_bytes"),
    neighborBytes: constants.get("neighbor_bytes"),
    transactionBytes: constants.get("transaction_bytes"),
    transactionTableBytes: constants.get("transaction_table_bytes"),
    initiatorBytes: constants.get("initiator_bytes"),
  }, deviceLimits);
});

test("a full root's payload takes its code and mark bytes and its values at their widths", () => {
  const capture = (max: number, count = 1) => ({ name: "c", code: 1, min: 0, max, count, payloadWord: 1 });
  const mixed = { captures: [capture(100), capture(1000, 2), capture(100_000), capture(2 ** 48 - 1)], timed: true };
  assert.equal(eventPayloadBytes(mixed), 2 + 1 + 2 * 2 + 4 + 6 + 4);
  assert.equal(eventPayloadBytes(mixed, true), 2 + 1 + 2 * 2 + 4 + 6 + 4 + 4);
});

function game(counts: { fields?: number; targets?: number; events?: number; captures?: number; words?: number }): GameModel {
  const captures = Array.from({ length: counts.captures ?? 0 }, (_, i) => ({ name: `c${i}`, code: i + 1, min: 0, max: 1, count: 1 }));
  return {
    classInfo: { name: "player", code: 1, root: false },
    fields: Array.from({ length: counts.fields ?? 1 }, (_, i) => ({ name: `f${i}`, value: 0 })),
    targets: Array.from({ length: counts.targets ?? 0 }, (_, i) => ({ name: `t${i}`, kind: "counter" as const })),
    predicates: [],
    operations: Array.from({ length: counts.events ?? 1 }, (_, i) => ({
      name: `e${i}`, predicate: 0, apply: [], reconcile: [],
      captures: i === 0 ? [
        ...captures,
        ...(counts.words ? [{ name: "inputs", code: captures.length + 1, min: 0, max: 1, count: counts.words, payloadWord: 1 }] : []),
      ] : [],
    })),
  };
}

test("a class at every device limit fits, one more of each is refused", () => {
  const atLimit = {
    fields: deviceLimits.fields, targets: deviceLimits.targets, events: deviceLimits.events,
    captures: deviceLimits.captures - 1, words: deviceLimits.payloadBytes - 2,
  };
  assert.deepEqual(deviceLimitProblems(game(atLimit)), []);
  const messages = (counts: Parameters<typeof game>[0]) => deviceLimitProblems(game({ ...atLimit, ...counts })).map(p => p.message);
  assert.deepEqual(messages({ fields: deviceLimits.fields + 1 }), ["Class player has 65 scalar fields; a device accepts at most 64",
    "Class player's state takes 260 B; a device holds at most 256 B"]);
  assert.deepEqual(messages({ targets: deviceLimits.targets + 1 }), ["Class player has 9 monotonic fields; a device accepts at most 8"]);
  assert.deepEqual(messages({ events: deviceLimits.events + 1 }), ["Class player has 65 events; a device accepts at most 64"]);
  assert.deepEqual(messages({ captures: deviceLimits.captures }), ["Class player has 65 captures in all events; a device accepts at most 64"]);
  assert.deepEqual(messages({ words: deviceLimits.payloadBytes - 1 }), [
    "Event player.e0 takes 97 B as a payload; a device accepts at most 96 B " +
      "(its code and mark bytes and its recorded values at their widths)",
  ]);
});

test("a timed event leaves four payload bytes for its recorded game time", () => {
  const timed = (words: number) => {
    const built = game({ words });
    built.operations[0].timed = true;
    return deviceLimitProblems(built).map(p => p.message);
  };
  assert.deepEqual(timed(deviceLimits.payloadBytes - 6), []);
  assert.deepEqual(timed(deviceLimits.payloadBytes - 5), [
    "Event player.e0 takes 97 B as a payload; a device accepts at most 96 B " +
      "(its code and mark bytes and its recorded values at their widths)",
  ]);
});

test("the runtime build reports an event whose payload is too large at the event", async () => {
  const temp = await mkdtemp(join(tmpdir(), "tet-device-limits-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    const build = async (count: number) => {
      await writeFile(join(temp, "game.ts"), `
        import { definePackage, deviceClass, event, number } from ${JSON.stringify(authoring)};
        export const player = deviceClass({ name: "player", state: { local: { health: number(100) } } });
        const inputs = player.input("set", { values: event.list(${count}, event.u32(0, 100_000)) });
        const set = player.state.local.health.set(inputs.values.at(0));
        player.on(inputs, set).precondition(player.state.local.health.atLeast(0), set);
        export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });
      `);
      const result = await buildGame(config, join(temp, `out-${count}`), { resourceLimit: 0 });
      return { result, report: result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic, temp)).join("") };
    };

    // Four bytes a value after the code and mark bytes: 23 values take 94 B, 24 take 98.
    const fits = await build(23);
    assert.ok(fits.result.files.length > 0, fits.report);
    const refused = await build(24);
    assert.deepEqual(refused.result.files, []);
    assert.match(refused.report,
      /game\.ts\(\d+,\d+\): error GAME1005: Event player\.set takes 98 B as a payload; a device accepts at most 96 B/);
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});
