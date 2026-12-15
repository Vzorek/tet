import { definePackage, defineGame, deviceClass, event, gameTime, number, seconds } from "../authoring.js";

// A synthetic fixture, not a port of any game: lasting timeline events (docs/sessions.md#lasting-events). A storm in a
// zone lasts 5 s unless the organizer's button gives it 20 s, or the console ends it sooner or makes it longer; a farm
// grows a grain each second while no storm is on in zone 0, and counts each storm's start and end. A storm heard late
// is placed at its time. A fog lasts 3 s and is applied when it is heard. The schedule sends a storm in zone 1 prepared,
// which every farm starts at game time 300 s by its own clock, and a bell, which does not last, prepared at 320 s.
export const game = defineGame({ state: {} });
export const storm = game.timelineEvent("storm", { zone: event.u32(0, 1) }, { lasts: seconds(5), late: "atItsTime" });
export const fog = game.timelineEvent("fog", {}, { lasts: seconds(3) });
export const bell = game.timelineEvent("bell", { rings: event.u32(1, 3) });
game.on("storm", storm.send({ zone: 0 })).precondition(storm.inactive({ zone: 0 }));
game.on("longStorm", storm.send({ zone: 0, length: 20 })).precondition(storm.inactive({ zone: 0 }));
game.on("fog", fog.send({}));

export const farm = deviceClass({
  name: "farm",
  state: { local: { ends: number({ min: 0, max: 100 }, 0), fogEnds: number({ min: 0, max: 100 }, 0),
    grain: number({ min: 0, max: 10_000 }, 0), rings: number({ min: 0, max: 100 }, 0),
    starts: number({ min: 0, max: 100 }, 0) } },
});
const { ends, fogEnds, grain, rings, starts } = farm.state.local;
farm.on(storm.start, starts.add(1));
farm.on(storm.end, ends.add(1));
farm.on(fog.end, fogEnds.add(1));
farm.on(bell, rings.add(bell.data.rings));
farm.every(1000, grain.add(1)).precondition(storm.inactive({ zone: 0 }));
farm.on("harvest", grain.add(10)).precondition(storm.active());

export default definePackage({
  root: "partial",
  classes: [farm],
  schedule: [
    { send: storm.send({ zone: 1, length: 3 }), at: gameTime(300), prepared: true },
    { send: bell.send({ rings: 2 }), at: gameTime(320), prepared: true },
  ],
  adapters: { game: { generic: "./game-generic.ts" }, farm: { generic: "./farm-generic.ts" } },
});
