import { defineAdapter } from '../../interface';
import type { GeneratorEvent, GeneratorOutput } from '../shared/contracts';

// One turn of the crank is one event; the gauge has three bars.
defineAdapter<'crankTurned', GeneratorEvent, GeneratorOutput, { bars: number }>({
  inputs: { crankTurned: 'cranked' },
  render: output => ({ bars: [output.started, output.half, output.full].filter(Boolean).length }),
});
