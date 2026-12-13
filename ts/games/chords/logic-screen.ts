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

type Sound = { cue: Cue; id: string } | { tones: Tone[]; id: string };

const digits = "0123456789abcdef";
const dark = "000000";
const cues = ["accept", "beep", "drop", "error", "points"];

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

/** A cue's name, or tones [[hz, ms], ...], as the firmware takes it; nothing for an unknown cue or an empty id. */
function soundOf(what: Cue | Tone[], id: string): Sound | undefined {
  const clean = cleanId(id);
  if (clean.length === 0) return undefined;

  if (typeof what === "string") {
    for (let i = 0; i < cues.length; i++) if (cues[i] === what) return { cue: what, id: clean };
    return undefined;
  }

  const tones: Tone[] = [];
  for (let i = 0; i < what.length && i < 16; i++) {
    const hz = what[i][0] | 0;
    tones.push([hz <= 0 ? 0 : whole(hz, 50, 10000), whole(what[i][1], 0, 5000)]);
  }
  return { tones: tones, id: clean };
}

/** A new frame: both strips dark and no sound. Make one in each render and return its `show()`. */
export function canvas(): Canvas {
  const displayLeds = strip(100);
  const statusLeds = strip(5);
  let sound: Sound | undefined;

  return {
    /** Column x from the left, row y from the top, 0 to 9. The 10×10 is wired row by row from the top left. */
    set(x, y, colour) {
      if (x >= 0 && x < 10 && y >= 0 && y < 10) displayLeds[y * 10 + x] = hex(colour);
    },
    /** LED i of the top strip from the left, 0 to 4. */
    status(i, colour) {
      if (i >= 0 && i < 5) statusLeds[i] = hex(colour);
    },
    /** The frame's sound, in place of an earlier one. */
    play(what, id) {
      sound = soundOf(what, id);
    },
    /** What render returns: both strips, and the sound. */
    show() {
      const out: { status: string; display: string; sound?: Sound } = { status: statusLeds.join(""), display: displayLeds.join("") };
      if (sound) out.sound = sound;
      return JSON.stringify(out);
    },
  };
}
