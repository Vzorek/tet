import { test } from "node:test";
import assert from "node:assert/strict";
import { adapterFile, buttonsFor, buttonsOf } from "../simulator/game.js";

// The buttons the simulator offers for a device are those of its class's adapter for its type (simulator/game.js).
const files = {
  "game.ts": `definePackage({ classes: [player], adapters: { player: { generic: "./player-generic.ts", semaphore: "./player-semaphore.ts",
    logic: "./player-logic.ts" } } });`,
  "player-generic.ts": `defineAdapter<typeof player>(game => ({ on: { pick: () => 1, "score-now": () => 2 } }));
definePoll<typeof player>((_now, hardware) => ({ button: hardware.read("button") > 0 }));`,
  "player-semaphore.ts": `defineAdapter<typeof player>(game => ({ on: { sw1_clicked: () => 1 } }));
definePoll<typeof player>((_now, hardware) => ({ button: hardware.read("sw1") > 0 || hardware.read("sw2") > 0 }));`,
  "player-logic.ts": `defineAdapter<typeof player, "logic">(game => ({ on: { left_enter_pressed: () => 1 } }));`,
  "extra.ts": `defineAdapter<typeof player, "robodeck">(game => ({ on: { boot: () => 1 } }));`,
  "loose.ts": `defineAdapter<typeof ghost>(game => ({ on: { scare: () => 1 } }));`,
};

test("buttons are keyed by class and device type, a typed defineAdapter's or the package's adapters key", () => {
  assert.deepEqual(buttonsOf(files), {
    player: {
      generic: { held: ["button"], pressed: ["pick", "score-now"] },
      semaphore: { held: ["sw1", "sw2"], pressed: ["sw1_clicked"] },
      logic: { held: [], pressed: ["left_enter_pressed"] },
      robodeck: { held: [], pressed: ["boot"] },
    },
    ghost: { "*": { held: [], pressed: ["scare"] } },
  });
});

test("a device gets its type's buttons, else its family's, else those of an adapter of no known type", () => {
  const buttons = buttonsOf(files);
  assert.deepEqual(buttonsFor(buttons, "player", "semaphore").held, ["sw1", "sw2"]);
  assert.deepEqual(buttonsFor(buttons, "player").pressed, ["pick", "score-now"]);
  assert.deepEqual(buttonsFor(buttons, "player", "logic-v2.1").pressed, ["left_enter_pressed"]);
  assert.deepEqual(buttonsFor(buttons, "ghost", "semaphore").pressed, ["scare"]);
  assert.deepEqual(buttonsFor(buttons, "player", "rg_box"), { held: [], pressed: [] });
  assert.deepEqual(buttonsFor(buttons, "nobody"), { held: [], pressed: [] });
});

test("a device's adapter file is found as its buttons are", () => {
  const all = { ...files, "player-generic.ts": "defineAdapter<typeof player>(game => ({ on: {} }));", "game.ts": `adapters: { player: { generic: "./player-generic.ts" } }` };
  assert.equal(adapterFile(all, "player"), "player-generic.ts");
  assert.equal(adapterFile(all, "ghost", "semaphore"), "loose.ts");
  assert.equal(adapterFile(all, "nobody"), undefined);
});
