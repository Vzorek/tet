import { defineAdapter } from '../../interface';
import type { PanelEvent, PanelOutput } from '../shared/contracts';

// Inputs and outputs over the serial console of tet/devices/semaphore.
defineAdapter<'tap' | 'light', PanelEvent, PanelOutput, PanelOutput & { paused: boolean }>({
  inputs: { tap: 'tapped', light: 'lit' },
  render: (output, game) => ({ ...output, paused: game.paused }),
});
