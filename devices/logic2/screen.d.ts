/** The Logic board's two LED strips. Import this helper from a logic2 device adapter. What is drawn stays until changed. */
export interface Colour {
  /** 0 to 255 each. */
  r: number;
  g: number;
  b: number;
}

/** The 10×10: column x from the left, row y from the top, 0 to 9. */
export const display: { set(x: number, y: number, colour: Colour): void; clear(): void };
/** The 5 LEDs on top: i from the left, 0 to 4. */
export const status: { set(i: number, colour: Colour): void; clear(): void };
/** What render returns: both strips as drawn so far. */
export function show(): string;
