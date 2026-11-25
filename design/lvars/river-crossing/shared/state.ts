import { defineState, LVar } from '../../interface';

export const places = ['mill', 'ford', 'island', 'village'] as const;
export type Place = (typeof places)[number];

// Every bridge that can be built. Two routes lead from the mill to the village.
export const bridges = ['mill-ford', 'ford-village', 'mill-island', 'island-village'] as const;
export type Bridge = (typeof bridges)[number];

export const ends: Readonly<Record<Bridge, readonly [Place, Place]>> = {
  'mill-ford': ['mill', 'ford'],
  'ford-village': ['ford', 'village'],
  'mill-island': ['mill', 'island'],
  'island-village': ['island', 'village'],
};

export const levels = { scout: 1, ranger: 2 } as const;

export const state = defineState({
  paths: LVar.network(places),
  patrols: LVar.levels({ max: 2 }),
});
