import { defineDeviceClass } from '../../interface';
import type { WellEvent } from '../shared/contracts';
import { state } from '../shared/state';

const well = defineDeviceClass('well', { events: ['bucketFilled'] satisfies readonly WellEvent[] });
well.on('bucketFilled', state.water.add(1));
