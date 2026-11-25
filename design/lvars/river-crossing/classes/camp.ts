import { defineDeviceClass } from '../../interface';
import type { CampEvent } from '../shared/contracts';
import { levels, state } from '../shared/state';

// Each camp raises the level of its own patrol; pressing again changes nothing.
const camp = defineDeviceClass('camp', {
  events: ['becameScouts', 'becameRangers'] satisfies readonly CampEvent[],
});
camp.on('becameScouts', state.patrols.reach(levels.scout));
camp.on('becameRangers', state.patrols.reach(levels.ranger));
