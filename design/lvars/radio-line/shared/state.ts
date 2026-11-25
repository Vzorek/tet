import { all, defineState, LVar } from '../../interface';

export const teams = ['red', 'blue'] as const;
export const sites = ['creek', 'meadow', 'ridge'] as const;
export type Team = (typeof teams)[number];
export type Site = (typeof sites)[number];

// Height each site adds to the line; the ridge alone gives long range.
export const heights: Readonly<Record<Site, number>> = { creek: 1, meadow: 2, ridge: 3 };
export const longRange = 3;
export const fullTank = 10;

const line = () => LVar.record({
  masts: LVar.set(sites),
  height: LVar.maximum({ min: 0, max: 3 }),
  fuel: LVar.counter({ maxPerWriter: 1000 }),
});

export const state = defineState({
  storm: LVar.flag(),
  red: line(),
  blue: line(),
});

// Thresholds shared by several classes; every class bundles only what it uses.
export const standing = (team: Team) => state[team].masts.containsAll(sites);
export const fuelled = (team: Team) => state[team].fuel.atLeast(fullTank);
export const ready = (team: Team) => all(standing(team), fuelled(team));
export const onAir = (team: Team) => all(ready(team), state.storm.raised());
