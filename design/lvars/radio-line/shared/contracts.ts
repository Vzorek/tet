export type ControlEvent = 'stormCalled';
export type MastEvent = 'raised';
export type MastOutput = { mast: 'up' | 'down' };
export type GeneratorEvent = 'cranked';
export type GeneratorOutput = { started: boolean; half: boolean; full: boolean };
export type AntennaOutput = {
  masts: 'standing' | 'missing';
  fuel: 'full' | 'low';
  signal: 'on-air' | 'silent';
  range: 'long' | 'short';
};
export type CacheOutput = { lock: 'locked' | 'unlocked' };
