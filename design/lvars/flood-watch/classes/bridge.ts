import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { BridgeEvent, BridgeOutput } from '../shared/contracts';
import { bridges, ends, route, state } from '../shared/state';

const [from, to] = ends[configuredChoice('bridge', bridges)];
const bridge = defineDeviceClass('bridge', { events: ['built'] satisfies readonly BridgeEvent[] });
bridge.on('built', state.routes.connect(from, to));
bridge.render({
  village: render.choose(route, 'reachable', 'cut-off'),
} satisfies { [K in keyof BridgeOutput]: Output<BridgeOutput[K]> });
