import { definePackage, defineGame, deviceClass, event, number, seconds, setup, Bounded, Sum } from "../authoring.js";

// Trouble in Town: teams complete tasks at stations around a town, raising their score and, with noisy tasks, the
// town's alarm; surveillance stations lower it; the organisers' disasters stop production in a district. The rules are
// in RULES.md, how they map to Tet in README.md.

/**
 * Each team's score, which only grows, and the one alarm, which stops at 0. `disasterLength` is how long an event
 * lasts, in ms.
 */
export const game = defineGame({
  params: { disasterLength: setup.number({ min: seconds(1), max: seconds(3600) }) },
  state: { global: { red: Sum(), blue: Sum(), alarm: Bounded({ min: 0, max: 1000 }, 0) } },
});

/**
 * A disaster or weather event begins (`on` 1) or ends (`on` 0) in a district. A station that hears of it late places it
 * at its time, so what it produced during it is gone.
 */
export const disaster = game.timelineEvent("disaster", { district: event.u32(0, 1), on: event.u32(0, 1) },
  { late: "atItsTime" });

// The organisers' buttons strike a district; the event ends by itself after `disasterLength`.
const northCalms = game.timer("northCalms"), southCalms = game.timer("southCalms");
game.on("disasterNorth", [disaster.send({ district: 0, on: 1 }), northCalms.start(game.params.disasterLength)]);
game.on("disasterSouth", [disaster.send({ district: 1, on: 1 }), southCalms.start(game.params.disasterLength)]);
game.on(northCalms, disaster.send({ district: 0, on: 0 }));
game.on(southCalms, disaster.send({ district: 1, on: 0 }));

/** A station where teams complete tasks: in a district, quiet (`noise` 0) or noisy. */
export const station = deviceClass({
  name: "station",
  params: {
    district: setup.number({ min: 0, max: 1 }, { values: { north: 0, south: 1 } }),
    noise: setup.number({ min: 0, max: 10 }),
  },
  state: { local: { supplies: number({ min: 0, max: 60_000 }, 0), struck: number({ min: 0, max: 1 }, 0) } },
});

const { red, blue, alarm } = game.state.global;
station.on("redTask", [red.add(1), alarm.add(station.params.noise)]);
station.on("blueTask", [blue.add(1), alarm.add(station.params.noise)]);
station.on(disaster, station.state.local.struck.set(disaster.data.on))
  .precondition(station.params.district.is(disaster.data.district));
station.every(seconds(10), station.state.local.supplies.add(1)).precondition(station.state.local.struck.atMost(0));

/** A surveillance station of the government: disabling it lowers the alarm, which stops at 0. */
export const surveillance = deviceClass({ name: "surveillance" });
surveillance.on("disable", alarm.subtract(1));

export default definePackage({
  root: "full",
  classes: [station, surveillance],
  adapters: {
    game: { generic: "./game-generic.ts" },
    station: { generic: "./station-generic.ts" },
    surveillance: { generic: "./surveillance-generic.ts" },
  },
});
