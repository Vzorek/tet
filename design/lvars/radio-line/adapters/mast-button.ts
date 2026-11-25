import { defineAdapter } from '../../interface';
import type { MastEvent, MastOutput } from '../shared/contracts';

defineAdapter<'buttonPressed', MastEvent, MastOutput, Record<string, never>>({
  inputs: { buttonPressed: 'raised' },
  render: () => ({}),
});
