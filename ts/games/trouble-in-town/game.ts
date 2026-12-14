import { definePackage, defineGame, deviceClass, event, keyed, number, seconds, setup, Bounded, Sum } from "../authoring.js";

// Trouble in Town: teams complete tasks at stations around a town, raising their score and, with noisy tasks, the
// town's alarm; surveillance stations lower it; the organisers' disasters stop production in a district. The rules are
// in RULES.md, how they map to Tet in README.md.

/** The teams, whose names the setup gives. */
export const teamNames = setup.names({ min: 2, max: 16 });

/**
 * Each team's score, which only grows, and the one alarm, which stops at 0. `disasterLength` is how long an event lasts
 * unless the organisers end it sooner, in ms. The root keeps whether an event is on in each district.
 */
export const game = defineGame({
  params: { disasterLength: setup.number({ min: seconds(1), max: seconds(3600) }) },
  state: {
    local: { north: number({ min: 0, max: 1 }, 0), south: number({ min: 0, max: 1 }, 0) },
    global: { teams: keyed({ points: Sum() }, teamNames), alarm: Bounded({ min: 0, max: 1000 }, 0) },
  },
});

/**
 * A disaster or weather event begins or ends in a district. A station that hears of either late places it at its time,
 * so what it produced during the event is gone.
 */
export const begins = game.timelineEvent("begins", { district: event.u32(0, 1) }, { late: "atItsTime" });
export const ends = game.timelineEvent("ends", { district: event.u32(0, 1) }, { late: "atItsTime" });

// The organisers' buttons begin an event in a district that has none on; it ends after `disasterLength`, or when the
// organisers end it sooner.
const { north, south } = game.state.local;
const northEnds = game.timer("northEnds"), southEnds = game.timer("southEnds");
game.on("beginNorth", [begins.send({ district: 0 }), north.set(1), northEnds.start(game.params.disasterLength)]).precondition(north.atMost(0));
game.on("beginSouth", [begins.send({ district: 1 }), south.set(1), southEnds.start(game.params.disasterLength)]).precondition(south.atMost(0));
game.on("endNorth", [ends.send({ district: 0 }), north.set(0), northEnds.cancel()]).precondition(north.atLeast(1));
game.on("endSouth", [ends.send({ district: 1 }), south.set(0), southEnds.cancel()]).precondition(south.atLeast(1));
game.on(northEnds, [ends.send({ district: 0 }), north.set(0)]);
game.on(southEnds, [ends.send({ district: 1 }), south.set(0)]);

/**
 * A station where a team completes tasks: in a district, quiet (`noise` 0) or noisy. The task is mocked: the station is
 * set up for one team, whose task its button completes.
 */
export const station = deviceClass({
  name: "station",
  params: {
    team: setup.key(teamNames),
    district: setup.number({ min: 0, max: 1 }, { values: { north: 0, south: 1 } }),
    noise: setup.number({ min: 0, max: 10 }),
  },
  state: { local: { supplies: number({ min: 0, max: 60_000 }, 0), struck: number({ min: 0, max: 1 }, 0) } },
});

const { teams, alarm } = game.state.global;
station.on("task", [teams.get(station.params.team).points.add(1), alarm.add(station.params.noise)]);
// Whether an event is on in the station's district: two never overlap there.
station.on(begins, station.state.local.struck.set(1)).precondition(station.params.district.is(begins.data.district));
station.on(ends, station.state.local.struck.set(0)).precondition(station.params.district.is(ends.data.district));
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
