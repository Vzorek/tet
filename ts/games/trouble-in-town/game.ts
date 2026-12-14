import { definePackage, defineGame, deviceClass, event, indexed, number, seconds, setup, Bounded, Sum } from "../authoring.js";

// Trouble in Town: teams complete tasks at stations around a town, raising their score and, with noisy tasks, the
// town's alarm; surveillance stations lower it; the organisers' disasters stop production in a district. The rules are
// in RULES.md, how they map to Tet in README.md.

/** Each team's score, which only grows, for up to four teams, and the one alarm, which stops at 0. */
export const game = defineGame({
  state: { global: {
    teams: indexed({ points: Sum() }, { count: 4 }),
    alarm: Bounded({ min: 0, max: 1000 }, 0),
  } },
});

/**
 * A disaster or weather event begins or ends in a district. A station that hears of either late places it at its time,
 * so what it produced during the event is gone.
 */
export const begins = game.timelineEvent("begins", { district: event.u32(0, 1) }, { late: "atItsTime" });
export const ends = game.timelineEvent("ends", { district: event.u32(0, 1) }, { late: "atItsTime" });

// The organisers' buttons begin and end an event in a district.
game.on("beginNorth", begins.send({ district: 0 }));
game.on("beginSouth", begins.send({ district: 1 }));
game.on("endNorth", ends.send({ district: 0 }));
game.on("endSouth", ends.send({ district: 1 }));

/**
 * A station where a team completes tasks: in a district, quiet (`noise` 0) or noisy. The task is mocked: the station is
 * set up for one team, whose task its button completes.
 */
export const station = deviceClass({
  name: "station",
  params: {
    team: setup.number({ min: 0, max: 3 }),
    district: setup.number({ min: 0, max: 1 }, { values: { north: 0, south: 1 } }),
    noise: setup.number({ min: 0, max: 10 }),
  },
  state: { local: { supplies: number({ min: 0, max: 60_000 }, 0), struck: number({ min: 0, max: 15 }, 0) } },
});

const { teams, alarm } = game.state.global;
station.on("task", [teams.get(station.params.team).points.add(1), alarm.add(station.params.noise)]);
// How many events are on in the station's district; an end with none on leaves it at 0.
station.on(begins, station.state.local.struck.add(1)).precondition(station.params.district.is(begins.data.district));
station.on(ends, station.state.local.struck.subtract(1)).precondition(station.params.district.is(ends.data.district));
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
