import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { deviceLimitProblems, deviceLimits } from "../analysis/device-limits.js";
import { buildNativeGame } from "../analysis/native-game.js";
import type { NativeGame } from "../analysis/native-model.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));
const header = fileURLToPath(new URL("../../../include/bricks/tet/bayou/limits.hpp", import.meta.url));

test("the build's device limits are the firmware's", async () => {
  const source = await readFile(header, "utf8");
  const constants = new Map([...source.matchAll(/inline constexpr std::size_t (\w+) = (\d+);/g)]
    .map(([, name, value]) => [name, Number(value)]));
  assert.deepEqual({
    fields: constants.get("fields"),
    targets: constants.get("targets"),
    events: constants.get("events"),
    payloadWords: constants.get("payload_words"),
    captures: constants.get("captures"),
    recordWords: constants.get("record_words"),
    keyedSlots: constants.get("keyed_slots"),
    stateBytes: constants.get("state_bytes"),
  }, deviceLimits);
});

function game(counts: { fields?: number; targets?: number; events?: number; captures?: number; words?: number }): NativeGame {
  const captures = Array.from({ length: counts.captures ?? 0 }, (_, i) => ({ name: `c${i}`, code: i + 1, min: 0, max: 1, count: 1 }));
  return {
    classInfo: { name: "player", code: 1, singleton: false },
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
    captures: deviceLimits.captures - 1, words: deviceLimits.payloadWords - 1,
  };
  assert.deepEqual(deviceLimitProblems(game(atLimit)), []);
  const messages = (counts: Parameters<typeof game>[0]) => deviceLimitProblems(game({ ...atLimit, ...counts })).map(p => p.message);
  assert.deepEqual(messages({ fields: deviceLimits.fields + 1 }), ["Class player has 65 scalar fields; a device accepts at most 64",
    "Class player's state takes 260 B; a device holds at most 256 B"]);
  assert.deepEqual(messages({ targets: deviceLimits.targets + 1 }), ["Class player has 9 monotonic fields; a device accepts at most 8"]);
  assert.deepEqual(messages({ events: deviceLimits.events + 1 }), ["Class player has 65 events; a device accepts at most 64"]);
  assert.deepEqual(messages({ captures: deviceLimits.captures }), ["Class player has 65 captures in all events; a device accepts at most 64"]);
  assert.deepEqual(messages({ words: deviceLimits.payloadWords }), [
    "Event player.e0 records 23 input words; a device accepts at most 22 (23 payload words, one of them the event code)",
  ]);
});

test("a timed event leaves one payload word for its recorded game time", () => {
  const timed = (words: number) => {
    const built = game({ words });
    built.operations[0].timed = true;
    return deviceLimitProblems(built).map(p => p.message);
  };
  assert.deepEqual(timed(deviceLimits.payloadWords - 2), []);
  assert.deepEqual(timed(deviceLimits.payloadWords - 1), [
    "Event player.e0 records 22 input words; a device accepts at most 21 " +
      "(23 payload words, one of them the event code, one its recorded game time)",
  ]);
});

test("the runtime build reports an event that records too many input words at the event", async () => {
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
        import { definePackage, DeviceClass, event, object, local } from ${JSON.stringify(authoring)};
        export const player = new DeviceClass("player", { state: object({ health: local.number(100) }) });
        const inputs = event.capture({ values: event.list(${count}, event.u32(0, 9)) });
        const set = player.state.health.set(inputs.values.at(0));
        player.registerEvent("set", inputs, player.state.health.atLeast(0), set, set);
        export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
      `);
      const result = await buildNativeGame(config, join(temp, `out-${count}`), { backend: "runtime", timeoutMs: 0 });
      return { result, report: result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic, temp)).join("") };
    };

    const fits = await build(deviceLimits.payloadWords - 1);
    assert.ok(fits.result.files.length > 0, fits.report);
    const refused = await build(deviceLimits.payloadWords);
    assert.deepEqual(refused.result.files, []);
    assert.match(refused.report,
      /game\.ts\(\d+,\d+\): error GAME1005: Event player\.set records 23 input words; a device accepts at most 22/);
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
});
