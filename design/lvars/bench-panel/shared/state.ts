import { defineState, every, LVar, seconds, since, total } from '../../interface';

export const sides = ['left', 'right'] as const;
export const state = defineState({
  fire: LVar.flag(),
  taps: LVar.counter({ maxPerWriter: 1000 }),
  touched: LVar.set(sides),
});

// Short times, so that a bench test can wait for them.
const tank = total(state.taps, every(seconds(2), state.fire.raised()));
export const full = tank.atLeast(10);
export const hot = since(state.fire.raised(), seconds(10));
