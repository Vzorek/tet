/**
 * The Logic board's two LED strips and its buzzer. Import this helper from a Logic device adapter. Each render draws on a
 * new `canvas()` and returns its `show()`; nothing stays from one render to the next.
 */
export interface Colour {
  /** 0 to 255 each. */
  r: number;
  g: number;
  b: number;
}

/** The rg_box's cues, each a few tones on the Logic board. */
export type Cue = "accept" | "beep" | "drop" | "error" | "points";
/** A tone: frequency in Hz (0 a rest, else 50 to 10000) and length in ms (to 5000). */
export type Tone = [hz: number, ms: number];

/** One frame of the board: both strips dark and no sound until drawn. */
export interface Canvas {
  /** An LED of the 10×10: column x from the left, row y from the top, 0 to 9. */
  set(x: number, y: number, colour: Colour): void;
  /** One of the 5 LEDs on top: i from the left, 0 to 4. */
  status(i: number, colour: Colour): void;
  /**
   * The frame's sound, a cue or up to 16 tones, in place of an earlier one. The board plays it once while each render
   * returns the same sound and id; a render without it rearms the pair. An unknown cue, or an empty id, is no sound.
   */
  play(sound: Cue | Tone[], id: string): void;
  /** What render returns: both strips and the sound. */
  show(): string;
}

/** A new frame. */
export function canvas(): Canvas;
