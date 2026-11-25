import { all, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { CacheOutput } from '../shared/contracts';
import { onAir } from '../shared/state';

// The shared prize: it opens only once both teams are on air.
const cache = defineDeviceClass('cache', { events: [] });
cache.render({
  lock: render.choose(all(onAir('red'), onAir('blue')), 'unlocked', 'locked'),
} satisfies { [K in keyof CacheOutput]: Output<CacheOutput[K]> });
