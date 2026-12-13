// The semaphore's 12 LEDs. Import this helper from a semaphore device adapter.

/** `#rrggbb`. */
export type Colour = string;

/** All 12 LEDs in one colour. */
export function fill(colour: Colour): Colour[];
/**
 * `value` of `max` as a bar from LED 0: `value` twelfths of `max`, rounded, are lit, so 0 lights none and `max` all 12;
 * the rest are dark. `max` is at least 1.
 */
export function charge(value: number, max: number, colour: Colour): Colour[];
/** What render returns: the 12 colours, LED 0 first. */
export function show(leds: Colour[]): string;
