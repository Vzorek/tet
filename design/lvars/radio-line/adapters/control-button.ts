import { defineAdapter } from '../../interface';
import type { ControlEvent } from '../shared/contracts';

defineAdapter<'buttonPressed', ControlEvent, Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'stormCalled' },
  render: () => ({}),
});
