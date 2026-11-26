import { defineDeviceClass } from '../../interface';
import type { BoilerEvent } from '../shared/contracts';
import { state } from '../shared/state';

const boiler = defineDeviceClass('boiler', { events: ['lit'] satisfies readonly BoilerEvent[] });
boiler.on('lit', state.boiler.raise());
