import { defineAdapter } from '../../interface';
import type { StationEvent } from '../shared/contracts';

// Illustrative hardware contract; real drivers provide the physical input.
defineAdapter<'buttonPressed', StationEvent, Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'pressed' },
  render: () => ({}),
});
