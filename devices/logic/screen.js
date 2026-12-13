/** The Logic board's two LED strips and its buzzer, for a device adapter of logic-v2.0 or logic-v2.1. See screen.d.ts and docs/screens.md. */
const digits = "0123456789abcdef";
const dark = "000000";
const cues = ["accept", "beep", "drop", "error", "points"];

function byte(value) {
  const clamped = Math.max(0, Math.min(255, value | 0));
  return digits.charAt(clamped >> 4) + digits.charAt(clamped & 15);
}

function hex(colour) {
  return byte(colour.r) + byte(colour.g) + byte(colour.b);
}

/** LEDs in the order of their strip's wiring, as 6 hex digits each. */
function strip(count) {
  const leds = [];
  for (let i = 0; i < count; i++) leds.push(dark);
  return leds;
}

function whole(value, min, max) {
  return Math.max(min, Math.min(max, value | 0));
}

/** The id as the firmware reads it: printable ASCII without quotes or backslashes, at most 64 bytes. */
function cleanId(id) {
  const text = String(id);
  let out = "";
  for (let i = 0; i < text.length && out.length < 64; i++) {
    const code = text.charCodeAt(i);
    if (code >= 32 && code < 127 && code !== 34 && code !== 92) out += text.charAt(i);
  }
  return out;
}

/** A cue's name, or tones [[hz, ms], ...], as the firmware takes it; nothing for an unknown cue or an empty id. */
function soundOf(what, id) {
  const clean = cleanId(id);
  if (clean.length === 0) return undefined;

  if (typeof what === "string") {
    for (let i = 0; i < cues.length; i++) if (cues[i] === what) return { cue: what, id: clean };
    return undefined;
  }

  const tones = [];
  for (let i = 0; i < what.length && i < 16; i++) {
    const hz = what[i][0] | 0;
    tones.push([hz <= 0 ? 0 : whole(hz, 50, 10000), whole(what[i][1], 0, 5000)]);
  }
  return { tones: tones, id: clean };
}

/** A new frame: both strips dark and no sound. Make one in each render and return its `show()`. */
export function canvas() {
  const displayLeds = strip(100);
  const statusLeds = strip(5);
  let sound;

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
      const out = { status: statusLeds.join(""), display: displayLeds.join("") };
      if (sound) out.sound = sound;
      return JSON.stringify(out);
    },
  };
}
