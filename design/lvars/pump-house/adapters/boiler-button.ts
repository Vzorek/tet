import { defineAdapter } from '../../interface';
import type { BoilerEvent } from '../shared/contracts';

defineAdapter<'buttonPressed', BoilerEvent, Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'lit' },
  render: () => ({}),
});
