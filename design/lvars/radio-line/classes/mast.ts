import { configuredChoice, defineDeviceClass, operations, render } from '../../interface';
import type { Output } from '../../interface';
import type { MastEvent, MastOutput } from '../shared/contracts';
import { heights, sites, state, teams } from '../shared/state';

const team = configuredChoice('team', teams);
const site = configuredChoice('site', sites);
const line = state[team];
const mast = defineDeviceClass('mast', { events: ['raised'] satisfies readonly MastEvent[] });

// Both operations are joins, so raising the same mast twice is harmless.
mast.on('raised', operations.together(line.masts.include(site), line.height.advanceTo(heights[site])));
mast.render({
  mast: render.choose(line.masts.contains(site), 'up', 'down'),
} satisfies { [K in keyof MastOutput]: Output<MastOutput[K]> });
