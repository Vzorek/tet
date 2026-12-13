/** The semaphore's 12 LEDs, for a semaphore device adapter. See screen.d.ts and docs/screens.md. */
const count = 12;
const dark = "#000000";

/** All 12 LEDs in one colour. */
export function fill(colour) {
  const leds = [];
  for (let i = 0; i < count; i++) leds.push(colour);
  return leds;
}

/**
 * `value` of `max` as a bar from LED 0: `value` twelfths of `max`, rounded, are lit, so 0 lights none and `max` all 12;
 * `max` is at least 1.
 */
export function charge(value, max, colour) {
  const lit = Math.min(count, Math.max(0, Math.round((value * count) / Math.max(1, max))));
  const leds = [];
  for (let i = 0; i < count; i++) leds.push(i < lit ? colour : dark);
  return leds;
}

/** What render returns. */
export function show(leds) {
  return JSON.stringify(leds);
}
