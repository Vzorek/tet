import { defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import { buttons, state } from '../shared/state';
import type { DoorOutput } from '../shared/contracts';

const door = defineDeviceClass('door', { events: [] });
door.render({
  lock: render.choose(state.pressed.containsAll(buttons), 'unlocked', 'locked'),
} satisfies { [K in keyof DoorOutput]: Output<DoorOutput[K]> });
