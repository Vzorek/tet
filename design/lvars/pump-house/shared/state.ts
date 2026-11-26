import { all, defineState, elapsed, every, LVar, minutes, seconds, since, total } from '../../interface';

export const pumps = ['north', 'south'] as const;

export const state = defineState({
  boiler: LVar.flag(),
  running: LVar.set(pumps),
  water: LVar.counter({ maxPerWriter: 1000 }),
});

// Each running pump adds 2 every 10 s of game time, counted from when it was switched
// on. Players add buckets by hand. Nothing of the pumping is stored or sent.
const tank = total(state.water, every(seconds(10), pumps.map(pump => state.running.contains(pump)), 2));

export const half = tank.atLeast(20);
export const full = tank.atLeast(40);
// The boiler needs a minute of fire, and then only 20 s more once the tank is full.
export const hot = since(state.boiler.raised(), minutes(1));
export const steam = since(all(full, hot), seconds(20));
export const evening = elapsed(minutes(10));
