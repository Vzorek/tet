import { defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { ChestOutput } from '../shared/contracts';
import { saved } from '../shared/state';

const chest = defineDeviceClass('chest', { events: [] });
chest.render({
  lock: render.choose(saved, 'unlocked', 'locked'),
} satisfies { [K in keyof ChestOutput]: Output<ChestOutput[K]> });
