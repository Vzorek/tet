/**
 * The RoboDeck's 64×64 panel. Import this helper from a robodeck device adapter. Each render draws on a new `canvas()` and
 * returns its `show()`; nothing stays from one render to the next.
 */
export interface Colour {
  /** 0 to 255 each. */
  r: number;
  g: number;
  b: number;
}

/**
 * One frame of the panel, black until drawn. Column x from the left, row y from the top, 0 to 63; what is off the panel is
 * left out, its colour too. A frame has at most 16 colours, black among them: a 17th is drawn as the nearest of them.
 */
export interface Canvas {
  /** A pixel. */
  set(x: number, y: number, colour: Colour): void;
  /** The w × h pixels from column x and row y on. */
  rect(x: number, y: number, w: number, h: number, colour: Colour): void;
  /** What render returns: the panel. */
  show(): string;
}

/** A new frame. */
export function canvas(): Canvas;
