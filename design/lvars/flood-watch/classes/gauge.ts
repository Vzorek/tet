import { configuredChoice, defineDeviceClass } from '../../interface';
import type { GaugeEvent } from '../shared/contracts';
import { state, water, waterLevels } from '../shared/state';

const level = configuredChoice('level', waterLevels);
const gauge = defineDeviceClass('gauge', { events: ['measured'] satisfies readonly GaugeEvent[] });
gauge.on('measured', state.water.advanceTo(water[level]));
