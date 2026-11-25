import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { GeneratorEvent, GeneratorOutput } from '../shared/contracts';
import { fuelled, state, teams } from '../shared/state';

const team = configuredChoice('team', teams);
const { fuel } = state[team];
const generator = defineDeviceClass('generator', { events: ['cranked'] satisfies readonly GeneratorEvent[] });

// A team may have any number of generators; their contributions add up.
generator.on('cranked', fuel.add(1));
generator.render({
  started: render.choose(fuel.atLeast(1), true, false),
  half: render.choose(fuel.atLeast(5), true, false),
  full: render.choose(fuelled(team), true, false),
} satisfies { [K in keyof GeneratorOutput]: Output<GeneratorOutput[K]> });
