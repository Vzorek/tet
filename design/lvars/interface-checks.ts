// Compile-time contract checks, not runtime/convergence tests.
import {
  all, defineDeviceClass, defineState, elapsed, every, LVar, minutes, operations, render, seconds, since, total,
} from './interface';

const state = defineState({
  puzzle: LVar.record({
    pressed: LVar.set(['north', 'south']),
    complete: LVar.flag(),
  }),
  progress: LVar.maximum({ min: 0, max: 10 }),
});
const root = defineDeviceClass('root', { events: ['start'] });

const supplies = LVar.counter({ maxPerWriter: 100 });
root.render({ ready: render.choose(supplies.atLeast(6), true, false) });
// @ts-expect-error Counters cannot be decremented or spent.
supplies.subtract(1);
// @ts-expect-error The counter discovers writers; it does not take a fixed roster.
LVar.counter({ writers: [], maxPerWriter: 100 });
// @ts-expect-error There is no exact current-value read in gameplay.
supplies.get();

const paths = LVar.network(['mill', 'ford', 'village']);
const skills = LVar.levels({ max: 3 });
root.render({ open: render.choose(all(paths.connected(['mill', 'village']), skills.reachedBy(2, 3)), true, false) });
operations.together(paths.connect('mill', 'ford'), skills.reach(1));
// @ts-expect-error Links must join declared nodes.
paths.connect('mill', 'castle');
// @ts-expect-error Connectivity cannot be cut.
paths.disconnect('mill', 'ford');
// @ts-expect-error Thresholds must also use declared nodes.
paths.connected(['castle']);
// @ts-expect-error A device cannot set another device's level.
skills.reach(1, 'other-device');
// @ts-expect-error There is no exact current-level read.
skills.get();

const pumped = total(supplies, every(seconds(10), state.puzzle.complete.raised(), 2));
root.render({ full: render.choose(all(pumped.atLeast(50), elapsed(minutes(5))), true, false) });
since(pumped.atLeast(10), seconds(30));
// @ts-expect-error Only counters can be filled.
total(state.progress);
// @ts-expect-error Flows depend on thresholds, not on values.
every(seconds(1), state.puzzle.complete);
// @ts-expect-error There is no exact current value.
pumped.get();

root.derive('complete-puzzle', all(
  state.puzzle.pressed.containsAll(['north', 'south']),
  state.progress.atLeast(3),
), state.puzzle.complete.raise());

root.on('start', operations.together(
  state.progress.advanceTo(3),
  operations.after(state.puzzle.complete.raised(), state.progress.advanceTo(10)),
));

// @ts-expect-error Ordinary mutable data cannot be a global state field.
defineState({ enabled: false });
// @ts-expect-error Set writes must belong to the declared universe.
state.puzzle.pressed.include('east');
// @ts-expect-error Thresholds must also use the declared universe.
state.puzzle.pressed.contains('east');
// @ts-expect-error LVars expose no unrestricted snapshot reads.
state.progress.get();
// @ts-expect-error Grow-only sets cannot remove members.
state.puzzle.pressed.remove('north');
// @ts-expect-error Handlers are operation descriptions, not arbitrary callbacks.
root.on('start', () => state.puzzle.complete.raise());
// @ts-expect-error Undeclared events are rejected.
root.on('stop', state.puzzle.complete.raise());
// @ts-expect-error Rendering observations cannot drive gameplay conditions.
operations.after(render.choose(state.puzzle.complete.raised(), true, false),
  state.progress.advanceTo(10));
