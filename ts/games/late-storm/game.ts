import { definePackage, defineGame, deviceClass, event, number } from "../authoring.js";

// A synthetic fixture, not a port of any game: timeline entries a device hears late, placed at their time
// (docs/sessions.md#late-entries). A farm grows a grain each second unless a storm is on; the organizer starts and ends
// the storm, a timeline event. A farm out of reach hears of a storm, and of a pause, only when it is back: it plays
// its ticks again as if it had heard them then. A harvest is the farm's own; a call asks the root, which involves it.
export const game = defineGame({ state: { local: { calls: number({ min: 0, max: 100 }, 0) } } });
export const storm = game.timelineEvent("storm", { on: event.u32(0, 1) }, { late: "atItsTime" });
const call = game.request("call", { n: event.u32(0, 9) });
game.on("storm", storm.send({ on: 1 }));
game.on("calm", storm.send({ on: 0 }));
game.on(call, game.state.local.calls.add(1)).precondition(game.state.local.calls.atMost(99));

export const farm = deviceClass({
  name: "farm",
  state: { local: { grain: number({ min: 0, max: 10_000 }, 0), stormy: number({ min: 0, max: 1 }, 0) } },
});
farm.on(storm, farm.state.local.stormy.set(storm.data.on));
farm.every(1000, farm.state.local.grain.add(1)).precondition(farm.state.local.stormy.atMost(0));
farm.on("harvest", farm.state.local.grain.add(10));
farm.on("call", call.send({ n: 1 }));

export default definePackage({
  root: "partial",
  late: { pause: "atItsTime" },
  classes: [farm],
  adapters: { game: { generic: "./game-generic.ts" }, farm: { generic: "./farm-generic.ts" } },
});
