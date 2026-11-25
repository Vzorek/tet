import { defineAdapter } from '../../interface';
import type { DamOutput } from '../shared/contracts';

defineAdapter<never, never, DamOutput, { text: string }>({
  inputs: {},
  render: (output, game) => ({ text: game.paused ? 'PAUSED' : output.dam.toUpperCase() }),
});
