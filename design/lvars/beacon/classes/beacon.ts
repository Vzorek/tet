import { defineDeviceClass, render } from '../../interface';
import { state } from '../shared/state';

// Pressing any beacon lights all of them.
const beacon = defineDeviceClass('beacon', { events: ['pressed'] });
beacon.on('pressed', state.lit.raise());
beacon.render({ lamp: render.choose(state.lit.raised(), 'on', 'off') });
