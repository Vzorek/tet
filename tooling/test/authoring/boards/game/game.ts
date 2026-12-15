import { after, all, Bounded, definePackage, defineGame, deviceClass, event, gameTime, number, physical, runtime, seconds, setup, Sum } from "./authoring.js";

// The game of the run on boards (devices/README.md#from-the-browser): something to do on every type of board, and one of each
// thing that a root, its page and its devices must agree on: a value all share, one the organizer changes, a timer, an
// event that lasts, and a schedule. Cutters cut wood for one pile and rest after it; in a storm nobody cuts.
export const game = defineGame({
  params: { each: runtime.number({ min: 1, max: 100 }, 1) },
  // The root keeps `pile`, which the organizer may put right; `total` is counted by all, without it.
  state: { global: { pile: Bounded({ min: 0, max: 60_000 }, 0), total: Sum(0) } },
});
const { pile, total } = game.state.global;

export const storm = game.timelineEvent("storm", { zone: event.u32(0, 1) }, { lasts: seconds(60) });
export const bell = game.timelineEvent("bell", { rings: event.u32(1, 3) });
// The button of the root. Not `.precondition(storm.inactive({ zone: 0 }))`: a root that restarts after an input whose rule reads
// what is underway cannot replay its records (`PartialSession::input` pushes the event as of the poll before it).
game.on("storm", storm.send({ zone: 0 }));

export const cutter = deviceClass({
  name: "cutter",
  params: { team: setup.number({ min: 0, max: 9 }) },
  physical: { card: physical.Flag() },
  state: { local: {
    cuts: number({ min: 0, max: 60_000 }, 0),
    wood: number({ min: 0, max: 60_000 }, 0),         // its cuts times its team, which tells what link of the setup it got
    tired: number({ min: 0, max: 1 }, 0),
    rests: number({ min: 0, max: 60_000 }, 0),
    storms: number({ min: 0, max: 100 }, 0),
    calms: number({ min: 0, max: 100 }, 0),
    rings: number({ min: 0, max: 1000 }, 0),
    knocks: number({ min: 0, max: 60_000 }, 0),
    button: number({ min: 0, max: 15 }, 0),           // the last button that did not cut, for a person to try each
    cards: number({ min: 0, max: 1 }, 0),             // whether a card ever lay on its reader
  } },
});
const { cuts, wood, tired, rests, storms, calms, rings, knocks, button, cards } = cutter.state.local;
const rest = cutter.timer("rest");
cutter.on("cut", [cuts.add(1), wood.add(cutter.params.team), pile.add(game.params.each), total.add(1), tired.set(1), rest.start(seconds(3))])
  .precondition(all(tired.atMost(0), storm.inactive()));
cutter.on(rest, [tired.set(0), rests.add(1)]);
cutter.on(storm.start, storms.add(1));
cutter.on(storm.end, calms.add(1));
const knock = cutter.input("knock", { which: event.u32(1, 15) });
cutter.on(knock, [knocks.add(1), button.set(knock.which)]);
cutter.every(seconds(1), cards.set(1)).precondition(all(cutter.physical.card.atLeast(1), cards.atMost(0)));
cutter.on(bell, rings.add(bell.data.rings));

export default definePackage({
  root: "full",
  classes: [cutter],
  // The last two are far off: the organizer does the first of them sooner, and skips the other.
  schedule: [
    { send: bell.send({ rings: 1 }), at: gameTime(30), prepared: true },
    { send: bell.send({ rings: 3 }), at: after(3600), prepared: true },
    { do: "pause", at: after(3600) },
  ],
  adapters: {
    game: { "s3-root": "./game-root.ts", generic: "./game-root.ts" },
    cutter: {
      semaphore: "./cutter-semaphore.ts", logic: "./cutter-logic.ts", robodeck: "./cutter-robodeck.ts",
      rg_box: "./cutter-rg-box.ts", "s3-root": "./cutter-s3-root.ts", generic: "./cutter-generic.ts",
    },
  },
});
