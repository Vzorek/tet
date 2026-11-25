import { defineAdapter } from '../../interface';
import type { DepotEvent, DepotOutput } from '../shared/contracts';

defineAdapter<'buttonPressed', DepotEvent, DepotOutput, { lampOn: boolean }>({
  inputs: { buttonPressed: 'filled' },
  render: output => ({ lampOn: output.sandbags === 'enough' }),
});
