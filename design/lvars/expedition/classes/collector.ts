import { defineDeviceClass } from '../../interface';
import { state } from '../shared/state';

// Any deployed collector can contribute using its stable device identity.
// One event means one new deposit; packet retries are not deposit events.
const collector = defineDeviceClass('collector', { events: ['deposited'] });
collector.on('deposited', state.supplies.add(1));
