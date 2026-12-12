import { definePackage, deviceClass, seconds, number } from "../authoring.js";

// Timers: an event starts one at its own recorded game time plus a delay, and the owner's
// device submits the follow-up when its game time gets there. The pending time is replicated state.
export const player = deviceClass({
  name: "player",
  state: { global: {
    presses: number({ min: 0, max: 1000 }, 0),
    rings: number({ min: 0, max: 1000 }, 0),
    left: number({ min: 0, max: 3 }, 0),
    ticks: number({ min: 0, max: 1000 }, 0),
  } },
});

// A press rings the alarm 30 seconds later; another press before then moves the alarm.
const ring = player.timer("ring");
const press = [player.state.global.presses.add(1), ring.start(seconds(30))];
player.on("press", press).precondition(player.state.global.presses.atLeast(0), press);
player.on(ring, player.state.global.rings.add(1)).precondition(player.state.global.rings.atLeast(0), player.state.global.rings.add(1));

// A periodic flow: tick starts itself again every 10 seconds while ticks are left, three after each start.
// Once none are left its guard fails, so the device submits nothing more; the pending time stays until a stop.
const tick = player.timer("tick");
const start = [player.state.global.left.set(3), tick.start(seconds(10))];
player.on("start", start).precondition(player.state.global.left.atLeast(0), start);
const ticked = [player.state.global.left.subtract(1), player.state.global.ticks.add(1), tick.start(seconds(10))];
player.on(tick, ticked).precondition(player.state.global.left.atLeast(1), ticked);
const stop = tick.cancel();
player.on("stop", stop).precondition(player.state.global.left.atLeast(0), stop);

// Its merge actions handle a late reschedule, and its root skips whole the events made during a pause their device had
// not heard of.
export default definePackage({ corrections: "liveCorrections", classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
