import { defineState, LVar } from '../../interface';

// Shared declarations contain no event handlers or device registrations.
// Every device currently replicates this whole state, regardless of its class.
export const buttons = ['north', 'south', 'west'] as const;
export const state = defineState({ pressed: LVar.set(buttons) });
