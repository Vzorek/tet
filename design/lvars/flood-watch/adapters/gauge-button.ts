import { defineAdapter } from '../../interface';
import type { GaugeEvent } from '../shared/contracts';

defineAdapter<'buttonPressed', GaugeEvent, Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'measured' },
  render: () => ({}),
});
