/** The RoboDeck's 64×64 panel. Import this helper from a robodeck device adapter. What is drawn stays until changed. */
export interface Colour {
  /** 0 to 255 each. */
  r: number;
  g: number;
  b: number;
}

/**
 * Column x from the left, row y from the top, 0 to 63; what is off the panel is left out, its colour too. A picture has at most 16
 * colours, black among them: a 17th is drawn as the nearest of them, until `clear()`.
 */
export const display: {
  set(x: number, y: number, colour: Colour): void;
  rect(x: number, y: number, w: number, h: number, colour: Colour): void;
  clear(): void;
};
/** What render returns: the panel as drawn so far. */
export function show(): string;
