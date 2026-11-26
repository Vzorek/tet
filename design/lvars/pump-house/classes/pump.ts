import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { PumpEvent, PumpOutput } from '../shared/contracts';
import { pumps, state } from '../shared/state';

const pump = configuredChoice('pump', pumps);
const device = defineDeviceClass('pump', { events: ['switchedOn'] satisfies readonly PumpEvent[] });
device.on('switchedOn', state.running.include(pump));
device.render({
  pump: render.choose(state.running.contains(pump), 'on', 'off'),
} satisfies { [K in keyof PumpOutput]: Output<PumpOutput[K]> });
