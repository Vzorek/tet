import { defineAdapter } from '../../interface';
import type { CampEvent } from '../shared/contracts';

defineAdapter<'key1Pressed' | 'key2Pressed', CampEvent, Record<string, never>, Record<string, never>>({
  inputs: { key1Pressed: 'becameScouts', key2Pressed: 'becameRangers' },
  render: () => ({}),
});
