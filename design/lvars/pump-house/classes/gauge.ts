import { defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { GaugeOutput } from '../shared/contracts';
import { evening, full, half, hot, steam } from '../shared/state';

const gauge = defineDeviceClass('gauge', { events: [] });
gauge.render({
  half: render.choose(half, true, false),
  full: render.choose(full, true, false),
  hot: render.choose(hot, true, false),
  steam: render.choose(steam, true, false),
  evening: render.choose(evening, true, false),
} satisfies { [K in keyof GaugeOutput]: Output<GaugeOutput[K]> });
