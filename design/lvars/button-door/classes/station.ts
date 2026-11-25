import { configuredChoice, defineDeviceClass } from '../../interface';
import { buttons, state } from '../shared/state';
import type { StationEvent } from '../shared/contracts';

const button = configuredChoice('button', buttons);
const station = defineDeviceClass('station', {
  events: ['pressed'] satisfies readonly StationEvent[],
});
station.on('pressed', state.pressed.include(button));
