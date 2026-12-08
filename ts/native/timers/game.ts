import { definePackage, DeviceClass, object, global, event, all, sequence, elapsed, seconds, minutes } from "../authoring.js";

// Timers read the game time each event recorded when its device created it, never a live clock.
export const player = new DeviceClass("player", {
  state: object({
    opened: global.number({ min: 0, max: 1 }, 0),
    score: global.number({ min: 0, max: 1000 }, 0),
  }),
});

// The door opens once the run has been running ten seconds. The guard reads only the recorded
// time, so the analyzer proves it stable: no concurrent event can change the outcome.
const open = player.state.opened.set(1);
player.registerEvent("open", elapsed(seconds(10)), open, sequence());

// After a minute, a press scores a recorded amount; the game time takes the word after the input.
const points = event.capture({ amount: event.u32(1, 5) });
const score = player.state.score.add(points.amount);
player.registerEvent("score", points, all(elapsed(minutes(1)), player.state.opened.atLeast(1)), score, sequence());

export default definePackage({
  // remoteReconciliation "always": the root replays each event whole in its Bayou history, whose recorded game times
  // these timers test (bayou_js_tests, bayou_node_tests); a refused event runs its (empty) merge action.
  root: "full",
  remoteReconciliation: "always",
  classes: [player],
  adapters: { player: { generic: "./player-generic.ts", "s3-root": "./player-s3-root.ts" } },
});
