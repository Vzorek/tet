import { defineDeviceClass } from '../../interface';
import type { ControlEvent } from '../shared/contracts';
import { state } from '../shared/state';

// The organizer's panel: calls the storm.
const control = defineDeviceClass('control', { events: ['stormCalled'] satisfies readonly ControlEvent[] });
control.on('stormCalled', state.storm.raise());
