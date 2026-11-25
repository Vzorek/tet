// Type-only imports of these contracts add no device executable code.
export type StationEvent = 'pressed';
export type DoorEvent = never;
export type DoorOutput = { lock: 'locked' | 'unlocked' };
