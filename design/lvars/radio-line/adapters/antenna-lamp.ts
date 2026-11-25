import { defineAdapter } from '../../interface';
import type { AntennaOutput } from '../shared/contracts';

defineAdapter<never, never, AntennaOutput, { lampOn: boolean }>({
  inputs: {},
  render: output => ({ lampOn: output.signal === 'on-air' }),
});
