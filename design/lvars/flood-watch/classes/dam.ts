import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { DamOutput } from '../shared/contracts';
import { sealed, teams } from '../shared/state';

const dam = defineDeviceClass('dam', { events: [] });
dam.render({
  dam: render.choose(sealed(configuredChoice('team', teams)), 'sealed', 'open'),
} satisfies { [K in keyof DamOutput]: Output<DamOutput[K]> });
