import { definePackage, deviceClass, global, seconds } from "../authoring.js";

// Timers: an event starts one at its own recorded game time plus a delay, and the owner's
// device submits the follow-up when its game time gets there. The pending time is replicated state.
export const player = deviceClass({
  name: "player",
  state: {
    presses: global.number({ min: 0, max: 1000 }, 0),
    rings: global.number({ min: 0, max: 1000 }, 0),
    left: global.number({ min: 0, max: 3 }, 0),
    ticks: global.number({ min: 0, max: 1000 }, 0),
  },
});

// A press rings the alarm 30 seconds later; another press before then moves the alarm.
const ring = player.timer("ring");
const press = [player.state.presses.add(1), ring.start(seconds(30))];
player.on("press", press).precondition(player.state.presses.atLeast(0), press);
player.on(ring, player.state.rings.add(1)).precondition(player.state.rings.atLeast(0), player.state.rings.add(1));

// A periodic flow: tick starts itself again every 10 seconds while ticks are left, three after each start.
// Once none are left its guard fails, so the device submits nothing more; the pending time stays until a stop.
const tick = player.timer("tick");
const start = [player.state.left.set(3), tick.start(seconds(10))];
player.on("start", start).precondition(player.state.left.atLeast(0), start);
const ticked = [player.state.left.subtract(1), player.state.ticks.add(1), tick.start(seconds(10))];
player.on(tick, ticked).precondition(player.state.left.atLeast(1), ticked);
const stop = tick.cancel();
player.on("stop", stop).precondition(player.state.left.atLeast(0), stop);

// Its merge actions handle a late reschedule, and its pausable build skips events made during a pause whole.
export default definePackage({ remoteReconciliation: "always", classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
