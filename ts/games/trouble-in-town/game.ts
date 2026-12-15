import { definePackage, defineGame, deviceClass, event, keyed, number, seconds, setup, Bounded, Sum } from "../authoring.js";

// Trouble in Town: teams complete tasks at stations around a town, raising their score and, with noisy tasks, the
// town's alarm; surveillance stations lower it; the organisers' disasters stop production in a district. The rules are
// in RULES.md, how they map to Tet in README.md.

/** The teams, whose names the setup gives. */
export const teamNames = setup.names({ min: 2, max: 16 });

/**
 * Each team's score, which only grows, and the one alarm, which stops at 0. `disasterLength` is how long an event lasts
 * unless the organisers end it sooner, in seconds.
 */
export const game = defineGame({
  params: { disasterLength: setup.number({ min: 1, max: 3600 }) },
  state: { global: { teams: keyed({ points: Sum() }, teamNames), alarm: Bounded({ min: 0, max: 1000 }, 0) } },
});

/**
 * A disaster or weather event in a district: it lasts `disasterLength`, unless the organisers end it sooner or make it
 * longer (`end <n>` on the root's console). A station that hears of it, or of its end, late places it at its time, so
 * what it produced during the event is gone.
 */
export const disaster = game.timelineEvent("disaster", { district: event.u32(0, 1) }, { lasts: seconds(30), late: "atItsTime" });

// The organisers' buttons begin an event in a district that has none on.
game.on("beginNorth", disaster.send({ district: 0, length: game.params.disasterLength })).precondition(disaster.inactive({ district: 0 }));
game.on("beginSouth", disaster.send({ district: 1, length: game.params.disasterLength })).precondition(disaster.inactive({ district: 1 }));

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
// Whether an event is on in the station's district, from its start to its end by the station's own clock: two never
// overlap there. Production stops meanwhile.
const { struck } = station.state.local;
station.on(disaster.start, struck.set(1)).precondition(station.params.district.is(disaster.data.district));
station.on(disaster.end, struck.set(0)).precondition(station.params.district.is(disaster.data.district));
station.every(seconds(10), station.state.local.supplies.add(1)).precondition(struck.atMost(0));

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
