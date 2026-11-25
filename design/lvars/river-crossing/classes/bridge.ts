import { configuredChoice, defineDeviceClass } from '../../interface';
import type { BridgeEvent } from '../shared/contracts';
import { bridges, ends, state } from '../shared/state';

const [from, to] = ends[configuredChoice('bridge', bridges)];
const bridge = defineDeviceClass('bridge', { events: ['built'] satisfies readonly BridgeEvent[] });
bridge.on('built', state.paths.connect(from, to));
