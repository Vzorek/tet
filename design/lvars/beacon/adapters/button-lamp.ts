import { defineAdapter } from '../../interface';

// Illustrative hardware contract: one button and one lamp.
defineAdapter<'buttonPressed', 'pressed', { lamp: 'on' | 'off' }, { lampOn: boolean }>({
  inputs: { buttonPressed: 'pressed' },
  render: output => ({ lampOn: output.lamp === 'on' }),
});
