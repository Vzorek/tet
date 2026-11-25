import { defineAdapter } from '../../interface';
import type { SirenOutput } from '../shared/contracts';

defineAdapter<never, never, SirenOutput, { lampOn: boolean }>({
  inputs: {},
  render: output => ({ lampOn: output.village === 'in-danger' }),
});
