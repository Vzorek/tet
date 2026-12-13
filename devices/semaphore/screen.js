/** The semaphore's 12 LEDs, for a semaphore device adapter. See screen.d.ts and docs/screens.md. */
const count = 12;
const dark = "#000000";

/** All 12 LEDs in one colour. */
export function fill(colour) {
  const leds = [];
  for (let i = 0; i < count; i++) leds.push(colour);
  return leds;
}

/** `value` of `max` as a bar from LED 0: LED i is lit while `value` is over i twelfths of `max`, in whole numbers. */
export function charge(value, max, colour) {
  const step = Math.floor(max / count);
  const leds = [];
  for (let i = 0; i < count; i++) leds.push(value > i * step ? colour : dark);
  return leds;
}

/** What render returns. */
export function show(leds) {
  return JSON.stringify(leds);
}
