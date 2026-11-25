import { defineState, LVar } from '../../interface';

export const state = defineState({
  alarm: LVar.flag(),
  checkpoint: LVar.maximum({ min: 0, max: 5 }),
  supplies: LVar.counter({
    maxPerWriter: 100,
  }),
});
