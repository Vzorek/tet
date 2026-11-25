import { defineAdapter } from '../../interface';
import type { CacheOutput } from '../shared/contracts';

defineAdapter<never, never, CacheOutput, { unlocked: boolean }>({
  inputs: {},
  render: output => ({ unlocked: output.lock === 'unlocked' }),
});
