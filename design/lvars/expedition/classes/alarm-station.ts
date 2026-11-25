import { defineDeviceClass } from '../../interface';
import { state } from '../shared/state';

const station = defineDeviceClass('alarm-station', { events: ['alarmPressed'] });
station.on('alarmPressed', state.alarm.raise());
