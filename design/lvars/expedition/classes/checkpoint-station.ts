import { defineDeviceClass } from '../../interface';
import { state } from '../shared/state';

const checkpoint = defineDeviceClass('checkpoint-station', { events: ['reached'] });
checkpoint.on('reached', state.checkpoint.advanceTo(3));
