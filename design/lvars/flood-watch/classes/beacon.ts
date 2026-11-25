import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { BeaconEvent, BeaconOutput } from '../shared/contracts';
import { beacons, state, teams } from '../shared/state';

const team = configuredChoice('team', teams);
const site = configuredChoice('site', beacons);
const beacon = defineDeviceClass('beacon', { events: ['lit'] satisfies readonly BeaconEvent[] });
beacon.on('lit', state[team].beacons.include(site));
beacon.render({
  beacon: render.choose(state[team].beacons.contains(site), 'lit', 'dark'),
} satisfies { [K in keyof BeaconOutput]: Output<BeaconOutput[K]> });
