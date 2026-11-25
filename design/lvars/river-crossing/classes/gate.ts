import { all, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { GateOutput } from '../shared/contracts';
import { levels, state } from '../shared/state';

// Any route will do, and any two patrols.
const route = state.paths.connected(['mill', 'village']);
const ready = state.patrols.reachedBy(2, levels.ranger);
const gate = defineDeviceClass('gate', { events: [] });
gate.render({
  route: render.choose(route, 'open', 'closed'),
  patrols: render.choose(ready, 'ready', 'training'),
  gate: render.choose(all(route, ready), 'open', 'closed'),
} satisfies { [K in keyof GateOutput]: Output<GateOutput[K]> });
