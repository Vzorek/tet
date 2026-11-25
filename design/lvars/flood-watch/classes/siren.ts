import { defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { SirenOutput } from '../shared/contracts';
import { evacuated } from '../shared/state';

const siren = defineDeviceClass('siren', { events: [] });
siren.render({
  village: render.choose(evacuated, 'evacuated', 'in-danger'),
} satisfies { [K in keyof SirenOutput]: Output<SirenOutput[K]> });
