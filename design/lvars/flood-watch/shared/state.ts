import { all, defineState, LVar } from '../../interface';

export const teams = ['red', 'blue'] as const;
export const places = ['camp', 'mill', 'ford', 'island', 'village'] as const;
export const beacons = ['ridge', 'tower'] as const;
export const waterLevels = ['rising', 'critical'] as const;
export const bridges = ['camp-mill', 'mill-ford', 'mill-island', 'ford-village'] as const;
export type Team = (typeof teams)[number];
export type Place = (typeof places)[number];
export type Bridge = (typeof bridges)[number];

export const ends: Readonly<Record<Bridge, readonly [Place, Place]>> = {
  'camp-mill': ['camp', 'mill'],
  'mill-ford': ['mill', 'ford'],
  'mill-island': ['mill', 'island'],
  'ford-village': ['ford', 'village'],
};
export const water = { rising: 1, critical: 2 } as const;
export const rank = { scout: 1, ranger: 2 } as const;
export const sandbagGoal = 8;

const team = () => LVar.record({
  beacons: LVar.set(beacons),
  sandbags: LVar.counter({ maxPerWriter: 1000 }),
  scouts: LVar.levels({ max: 2 }),
});

export const state = defineState({
  red: team(),
  blue: team(),
  routes: LVar.network(places),
  warning: LVar.flag(),
  water: LVar.maximum({ min: 0, max: 2 }),
});

// A team's own work.
export const filled = (t: Team) => state[t].sandbags.atLeast(sandbagGoal);
export const lit = (t: Team) => state[t].beacons.containsAll(beacons);
export const trained = (t: Team) => state[t].scouts.reachedBy(2, rank.ranger);

// Work shared by both teams.
export const measured = state.water.atLeast(water.critical);
export const route = state.routes.connected(['camp', 'village']);
export const warned = state.warning.raised();

export const sealed = (t: Team) => all(filled(t), lit(t), measured);
export const evacuated = all(route, warned, trained('red'), trained('blue'));
export const saved = all(sealed('red'), sealed('blue'), evacuated);
