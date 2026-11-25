import { defineAdapter } from '../../interface';
import type { BridgeEvent } from '../shared/contracts';

defineAdapter<'buttonPressed', BridgeEvent, Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'built' },
  render: () => ({}),
});
