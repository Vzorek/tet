import { configuredChoice, defineDeviceClass, operations, render } from '../../interface';
import type { Output } from '../../interface';
import type { PanelEvent, PanelOutput } from '../shared/contracts';
import { full, hot, sides, state } from '../shared/state';

const side = configuredChoice('side', sides);
const panel = defineDeviceClass('panel', { events: ['tapped', 'lit'] satisfies readonly PanelEvent[] });
panel.on('tapped', operations.together(state.taps.add(1), state.touched.include(side)));
panel.on('lit', state.fire.raise());
panel.render({
  both: render.choose(state.touched.containsAll(sides), true, false),
  three: render.choose(state.taps.atLeast(3), true, false),
  fire: render.choose(state.fire.raised(), true, false),
  hot: render.choose(hot, true, false),
  full: render.choose(full, true, false),
} satisfies { [K in keyof PanelOutput]: Output<PanelOutput[K]> });
