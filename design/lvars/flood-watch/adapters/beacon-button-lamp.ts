import { defineAdapter } from '../../interface';
import type { BeaconEvent, BeaconOutput } from '../shared/contracts';

defineAdapter<'buttonPressed', BeaconEvent, BeaconOutput, { lampOn: boolean }>({
  inputs: { buttonPressed: 'lit' },
  render: output => ({ lampOn: output.beacon === 'lit' }),
});
