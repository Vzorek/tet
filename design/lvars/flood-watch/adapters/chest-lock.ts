import { defineAdapter } from '../../interface';
import type { ChestOutput } from '../shared/contracts';

defineAdapter<never, never, ChestOutput, { unlocked: boolean }>({
  inputs: {},
  render: output => ({ unlocked: output.lock === 'unlocked' }),
});
