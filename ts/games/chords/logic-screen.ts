/*
 * The Logic board's screen helper, devices/logic/screen.js with the types of its screen.d.ts, copied into this folder so
 * that `tet test` and `tet studio` open the folder on its own (docs/screens.md). ts/test/logic-screen.test.ts checks
 * that it declares the types of screen.d.ts and draws as the original does.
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

const digits = "0123456789abcdef";
const dark = "000000";

function byte(value: number): string {
  const clamped = Math.max(0, Math.min(255, value | 0));
  return digits.charAt(clamped >> 4) + digits.charAt(clamped & 15);
}

function hex(colour: Colour): string {
  return byte(colour.r) + byte(colour.g) + byte(colour.b);
}

/** LEDs in the order of their strip's wiring, as 6 hex digits each. */
function strip(count: number): string[] {
  const leds: string[] = [];
  for (let i = 0; i < count; i++) leds.push(dark);
  return leds;
}

const displayLeds = strip(100);
const statusLeds = strip(5);

function clear(leds: string[]): void {
  for (let i = 0; i < leds.length; i++) leds[i] = dark;
}

/** The 10×10: column x from the left, row y from the top, 0 to 9. */
export const display: { set(x: number, y: number, colour: Colour): void; clear(): void } = {
  /** Column x from the left, row y from the top, 0 to 9. The 10×10 is wired row by row from the top left. */
  set(x, y, colour) {
    if (x >= 0 && x < 10 && y >= 0 && y < 10) displayLeds[y * 10 + x] = hex(colour);
  },
  clear() { clear(displayLeds); },
};

/** The 5 LEDs on top: i from the left, 0 to 4. */
export const status: { set(i: number, colour: Colour): void; clear(): void } = {
  /** LED i from the left, 0 to 4. */
  set(i, colour) {
    if (i >= 0 && i < 5) statusLeds[i] = hex(colour);
  },
  clear() { clear(statusLeds); },
};

const cues = ["accept", "beep", "drop", "error", "points"];
let sound: { cue: Cue; id: string } | { tones: Tone[]; id: string } | undefined;

function whole(value: number, min: number, max: number): number {
  return Math.max(min, Math.min(max, value | 0));
}

/** The id as the firmware reads it: printable ASCII without quotes or backslashes, at most 64 bytes. */
function cleanId(id: string): string {
  const text = String(id);
  let out = "";
  for (let i = 0; i < text.length && out.length < 64; i++) {
    const code = text.charCodeAt(i);
    if (code >= 32 && code < 127 && code !== 34 && code !== 92) out += text.charAt(i);
  }
  return out;
}

/**
 * The piezo. `play` plays a cue or up to 16 tones once, until the sound or the id changes; `clear` takes it away, which rearms
 * the same pair. An unknown cue, or an empty id, is no sound.
 */
export const buzzer: { play(sound: Cue | Tone[], id: string): void; clear(): void } = {
  /** A cue's name, or tones [[hz, ms], ...]; played once until the sound or the id changes. */
  play(what, id) {
    const clean = cleanId(id);
    sound = undefined;
    if (clean.length === 0) return;
    if (typeof what === "string") {
      for (let i = 0; i < cues.length; i++) if (cues[i] === what) sound = { cue: what, id: clean };
      return;
    }
    const tones: Tone[] = [];
    for (let i = 0; i < what.length && i < 16; i++) {
      const hz = what[i][0] | 0;
      tones.push([hz <= 0 ? 0 : whole(hz, 50, 10000), whole(what[i][1], 0, 5000)]);
    }
    sound = { tones: tones, id: clean };
  },
  clear() { sound = undefined; },
};

/** What render returns: both strips as drawn so far, and the sound. */
export function show(): string {
  const out: { status: string; display: string; sound?: typeof sound } = { status: statusLeds.join(""), display: displayLeds.join("") };
  if (sound) out.sound = sound;
  return JSON.stringify(out);
}
