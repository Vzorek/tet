import { defineAdapter } from '../../interface';
import type { AntennaOutput } from '../shared/contracts';

// Show what the team still has to do, then the result.
defineAdapter<never, never, AntennaOutput, { text: string }>({
  inputs: {},
  render: (output, game) => {
    if (game.paused) return { text: 'PAUSED' };
    if (output.signal === 'on-air') return { text: `ON AIR (${output.range})` };
    if (output.masts === 'missing') return { text: 'RAISE MASTS' };
    if (output.fuel === 'low') return { text: 'ADD FUEL' };
    return { text: 'WAIT FOR STORM' };
  },
});
