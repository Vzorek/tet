import { defineAdapter } from '../../interface';
import type { WellEvent } from '../shared/contracts';

defineAdapter<'buttonPressed', WellEvent, Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'bucketFilled' },
  render: () => ({}),
});
