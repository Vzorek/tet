import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { AntennaOutput } from '../shared/contracts';
import { fuelled, longRange, onAir, standing, state, teams } from '../shared/state';

// A team's status display. It takes no input: the line goes on air by itself
// once all masts stand, the tank is full and the storm has arrived.
const team = configuredChoice('team', teams);
const antenna = defineDeviceClass('antenna', { events: [] });
antenna.render({
  masts: render.choose(standing(team), 'standing', 'missing'),
  fuel: render.choose(fuelled(team), 'full', 'low'),
  signal: render.choose(onAir(team), 'on-air', 'silent'),
  range: render.choose(state[team].height.atLeast(longRange), 'long', 'short'),
} satisfies { [K in keyof AntennaOutput]: Output<AntennaOutput[K]> });
