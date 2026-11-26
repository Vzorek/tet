import { defineAdapter } from '../../interface';
import type { GaugeOutput } from '../shared/contracts';

defineAdapter<never, never, GaugeOutput, GaugeOutput>({
  inputs: {},
  render: output => ({ ...output }),
});
