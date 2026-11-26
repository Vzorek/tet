import { defineAdapter } from '../../interface';
import type { PumpEvent, PumpOutput } from '../shared/contracts';

defineAdapter<'buttonPressed', PumpEvent, PumpOutput, { lampOn: boolean }>({
  inputs: { buttonPressed: 'switchedOn' },
  render: output => ({ lampOn: output.pump === 'on' }),
});
