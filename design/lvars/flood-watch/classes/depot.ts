import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { DepotEvent, DepotOutput } from '../shared/contracts';
import { filled, state, teams } from '../shared/state';

const team = configuredChoice('team', teams);
const depot = defineDeviceClass('depot', { events: ['filled'] satisfies readonly DepotEvent[] });
depot.on('filled', state[team].sandbags.add(1));
depot.render({
  sandbags: render.choose(filled(team), 'enough', 'missing'),
} satisfies { [K in keyof DepotOutput]: Output<DepotOutput[K]> });
