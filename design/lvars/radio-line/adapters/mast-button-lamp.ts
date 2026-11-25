import { defineAdapter } from '../../interface';
import type { MastEvent, MastOutput } from '../shared/contracts';

defineAdapter<'buttonPressed', MastEvent, MastOutput, { lampOn: boolean }>({
  inputs: { buttonPressed: 'raised' },
  render: output => ({ lampOn: output.mast === 'up' }),
});
