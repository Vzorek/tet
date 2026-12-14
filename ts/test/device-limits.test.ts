import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { deviceLimitProblems, deviceLimits } from "../analysis/device-limits.js";
import type { GameModel } from "../analysis/game-model.js";

const header = fileURLToPath(new URL("../../../include/bricks/tet/device_limits.hpp", import.meta.url));

test("the build's device limits are the firmware's", async () => {
  const source = await readFile(header, "utf8");
  const constants = new Map([...source.matchAll(/inline constexpr std::size_t (\w+) = (\d+);/g)]
    .map(([, name, value]) => [name, Number(value)]));
  assert.deepEqual({
    fields: constants.get("fields"),
    targets: constants.get("targets"),
    events: constants.get("events"),
    captures: constants.get("captures"),
    entries: constants.get("entries"),
    gameValues: constants.get("game_values"),
    stateBytes: constants.get("state_bytes"),
    neighborhoodBytes: constants.get("neighborhood_bytes"),
    neighborBytes: constants.get("neighbor_bytes"),
    transactionBytes: constants.get("transaction_bytes"),
    transactionTableBytes: constants.get("transaction_table_bytes"),
    initiatorBytes: constants.get("initiator_bytes"),
    transactionSides: constants.get("transaction_sides"),
    heldWriteBytes: constants.get("held_write_bytes"),
  }, deviceLimits);
});

function game(counts: { fields?: number; targets?: number; events?: number; captures?: number }): GameModel {
  const captures = Array.from({ length: counts.captures ?? 0 }, (_, i) => ({ name: `c${i}`, code: i + 1, min: 0, max: 1, count: 1 }));
  return {
    classInfo: { name: "player", code: 1, root: false },
    fields: Array.from({ length: counts.fields ?? 1 }, (_, i) => ({ name: `f${i}`, value: 0 })),
    targets: Array.from({ length: counts.targets ?? 0 }, (_, i) => ({ name: `t${i}`, kind: "counter" as const })),
    predicates: [],
    operations: Array.from({ length: counts.events ?? 1 }, (_, i) => ({
      name: `e${i}`, predicate: 0, apply: [], reconcile: [],
      captures: i === 0 ? captures : [],
    })),
  };
}

test("a class at every device limit fits, one more of each is refused", () => {
  // Its own LVar components share the state values with its scalar fields.
  const atLimit = {
    fields: deviceLimits.fields - deviceLimits.targets, targets: deviceLimits.targets, events: deviceLimits.events,
    captures: deviceLimits.captures,
  };
  assert.deepEqual(deviceLimitProblems(game(atLimit)), []);
  const messages = (counts: Parameters<typeof game>[0]) => deviceLimitProblems(game({ ...atLimit, ...counts })).map(p => p.message);
  const state = "Class player's state takes 260 B; a device holds at most 256 B";
  const values = "Class player has 65 state values (scalar fields and its own LVar components); a device accepts at most 64";
  assert.deepEqual(messages({ fields: atLimit.fields + 1 }), [state, values]);
  assert.deepEqual(messages({ targets: deviceLimits.targets + 1 }),
    ["Class player has 9 monotonic fields; a device accepts at most 8", state, values]);
  assert.deepEqual(messages({ events: deviceLimits.events + 1 }),
    ["Class player has 65 events, request rules, reactions and transaction rules; a device accepts at most 64"]);
  assert.deepEqual(messages({ captures: deviceLimits.captures + 1 }),
    ["Class player has 97 captures in all events, request rules, reactions and transaction rules; a device accepts at most 96"]);
});

test("a class takes at most 16 sides in transactions, the firmware's table", () => {
  const sides = (count: number): GameModel => ({
    ...game({}),
    transactions: Array.from({ length: count }, (_, i) => ({
      name: `t${i}`, code: i + 1, role: "initiator" as const, onPart: "assumeFailed" as const, giveUpAfter: 20_000,
      counterpart: 0, writes: false, data: [], offer: [], answer: [],
    })),
  });
  assert.deepEqual(deviceLimitProblems(sides(deviceLimits.transactionSides)), []);
  assert.deepEqual(deviceLimitProblems(sides(deviceLimits.transactionSides + 1)).map(p => p.message),
    ["Class player has 17 sides in transactions; a device accepts at most 16"]);
});
