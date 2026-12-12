/**
 * The Logic board's two LED strips and its buzzer. Import this helper from a logic2 device adapter. What is drawn, and the
 * sound, stay until changed.
 */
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
/** The rg_box's cues, each a few tones on the Logic board. */
export type Cue = "accept" | "beep" | "drop" | "error" | "points";
/** A tone: frequency in Hz (0 a rest, else 50 to 10000) and length in ms (to 5000). */
export type Tone = [hz: number, ms: number];
/**
 * The piezo. `play` plays a cue or up to 16 tones once, until the sound or the id changes; `clear` takes it away, which rearms
 * the same pair. An unknown cue, or an empty id, is no sound.
 */
export const buzzer: { play(sound: Cue | Tone[], id: string): void; clear(): void };
/** What render returns: both strips as drawn so far, and the sound. */
export function show(): string;
