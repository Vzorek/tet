/** The semaphore's 12 LEDs, for a semaphore device adapter's render. See screen.d.ts and docs/screens.md. */
const count = 12;

/**
 * `value` of `max` as a bar from LED 0, on `leds`, the render's `api.leds`: `value` twelfths of `max`, rounded, are lit in
 * `colour`, so 0 lights none and `max` all 12; the rest are dark. `max` is at least 1.
 */
export function charge(leds, value, max, colour) {
  const lit = Math.min(count, Math.max(0, Math.round((value * count) / Math.max(1, max))));
  for (let i = 0; i < count; i++) leds.set(i, i < lit ? colour : 0);
}
