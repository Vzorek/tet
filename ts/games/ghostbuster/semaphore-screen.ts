/*
 * The `semaphore` screen helper, devices/semaphore/screen.js with the types of its screen.d.ts, copied into this folder
 * so that `tet test` and `tet studio` open the folder on its own (docs/screens.md). ts/test/semaphore-screen.test.ts runs
 * its tests on the original and on this copy.
 */

/** 0xrrggbb. */
export type Colour = number;

/** What the helper draws on: the render's `api.leds`. */
export interface Leds {
  set(index: number, colour: Colour): void;
}

const count = 12;

/**
 * `value` of `max` as a bar from LED 0, on `leds`, the render's `api.leds`: `value` twelfths of `max`, rounded, are lit in
 * `colour`, so 0 lights none and `max` all 12; the rest are dark. `max` is at least 1.
 */
export function charge(leds: Leds, value: number, max: number, colour: Colour): void {
  const lit = Math.min(count, Math.max(0, Math.round((value * count) / Math.max(1, max))));
  for (let i = 0; i < count; i++) leds.set(i, i < lit ? colour : 0);
}
