import { defineAdapter } from '../../interface';
import type { BridgeEvent, BridgeOutput } from '../shared/contracts';

defineAdapter<'buttonPressed', BridgeEvent, BridgeOutput, { lampOn: boolean }>({
  inputs: { buttonPressed: 'built' },
  render: output => ({ lampOn: output.village === 'reachable' }),
});
