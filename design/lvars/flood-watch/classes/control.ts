import { defineDeviceClass } from '../../interface';
import type { ControlEvent } from '../shared/contracts';
import { state } from '../shared/state';

// The organizer's button.
const control = defineDeviceClass('control', { events: ['warned'] satisfies readonly ControlEvent[] });
control.on('warned', state.warning.raise());
