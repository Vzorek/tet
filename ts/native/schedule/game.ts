import { definePackage, DeviceClass, object, global, all, due, sequence, seconds } from "../authoring.js";

// Scheduled events: an event schedules a follow-up at its own recorded game time plus a delay, and the owner's
// device submits the follow-up when its game time gets there. The pending time is replicated state.
export const player = new DeviceClass("player", {
  state: object({
    presses: global.number({ min: 0, max: 1000 }, 0),
    rings: global.number({ min: 0, max: 1000 }, 0),
    left: global.number({ min: 0, max: 3 }, 0),
    ticks: global.number({ min: 0, max: 1000 }, 0),
  }),
});

// A press rings the alarm 30 seconds later; another press before then moves the alarm.
const press = sequence(player.state.presses.add(1), player.schedule("ring", seconds(30)));
player.registerEvent("press", player.state.presses.atLeast(0), press, press);
const ring = player.state.rings.add(1);
player.registerEvent("ring", due(), ring, ring);

// A periodic flow: tick schedules itself every 10 seconds while ticks are left, three after each start.
// Once none are left its guard fails, so the device submits nothing more; the pending time stays until a stop.
const start = sequence(player.state.left.set(3), player.schedule("tick", seconds(10)));
player.registerEvent("start", player.state.left.atLeast(0), start, start);
const tick = sequence(player.state.left.subtract(1), player.state.ticks.add(1), player.schedule("tick", seconds(10)));
player.registerEvent("tick", all(due(), player.state.left.atLeast(1)), tick, tick);
const stop = player.cancel("tick");
player.registerEvent("stop", player.state.left.atLeast(0), stop, stop);

// Its merge actions handle a late reschedule, and its pausable build skips events made during a pause whole.
export default definePackage({ remoteReconciliation: "always", classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
