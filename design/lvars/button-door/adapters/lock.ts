import { defineAdapter } from '../../interface';
import type { DoorEvent, DoorOutput } from '../shared/contracts';

// Illustrative hardware output, independent of the game-state representation.
defineAdapter<never, DoorEvent, DoorOutput, { unlocked: boolean }>({
  inputs: {},
  render: output => ({ unlocked: output.lock === 'unlocked' }),
});
