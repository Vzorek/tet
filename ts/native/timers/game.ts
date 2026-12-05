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
  // remoteReconciliation "never", the default: every field is global, so the root judges each event's writes again at
  // commit and, if the guard fails there, drops them and runs its (empty) merge action.
  root: "full",
  classes: [player],
  adapters: { player: { generic: "./player-generic.ts" } },
});
