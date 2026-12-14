// The semaphore's 12 LEDs. Import this helper from a semaphore device adapter.

/** 0xrrggbb. */
export type Colour = number;

/** What the helper draws on: the render's `api.leds`. */
export interface Leds {
  set(index: number, colour: Colour): void;
}

/**
 * `value` of `max` as a bar from LED 0: `value` twelfths of `max`, rounded, are lit in `colour`, so 0 lights none and
 * `max` all 12; the rest are dark. `max` is at least 1.
 */
export function charge(leds: Leds, value: number, max: number, colour: Colour): void;
