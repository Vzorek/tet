/*
 * The semaphore's screen helper, devices/semaphore/screen.js with the types of its screen.d.ts, copied into this folder so
 * that `tet test` and `tet studio` open the folder on its own (docs/screens.md). ts/test/semaphore-screen.test.ts checks
 * that it declares the types of screen.d.ts and lights the LEDs as the original does.
 */

/** `#rrggbb`. */
export type Colour = string;

const count = 12;
const dark = "#000000";

/** All 12 LEDs in one colour. */
export function fill(colour: Colour): Colour[] {
  const leds: Colour[] = [];
  for (let i = 0; i < count; i++) leds.push(colour);
  return leds;
}

/** `value` of `max` as a bar from LED 0: LED i is lit while `value` is over i twelfths of `max`, in whole numbers. */
export function charge(value: number, max: number, colour: Colour): Colour[] {
  const step = Math.floor(max / count);
  const leds: Colour[] = [];
  for (let i = 0; i < count; i++) leds.push(value > i * step ? colour : dark);
  return leds;
}

/** What render returns. */
export function show(leds: Colour[]): string {
  return JSON.stringify(leds);
}
