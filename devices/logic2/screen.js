/** The Logic board's two LED strips, drawn by a logic2 device adapter. See screen.d.ts and docs/screens.md. */
const digits = "0123456789abcdef";
const dark = "000000";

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

const displayLeds = strip(100);
const statusLeds = strip(5);

function clear(leds) {
  for (let i = 0; i < leds.length; i++) leds[i] = dark;
}

export const display = {
  /** Column x from the left, row y from the top, 0 to 9. The 10×10 is wired row by row from the top left. */
  set(x, y, colour) {
    if (x >= 0 && x < 10 && y >= 0 && y < 10) displayLeds[y * 10 + x] = hex(colour);
  },
  clear() { clear(displayLeds); },
};

export const status = {
  /** LED i from the left, 0 to 4. */
  set(i, colour) {
    if (i >= 0 && i < 5) statusLeds[i] = hex(colour);
  },
  clear() { clear(statusLeds); },
};

/** What render returns: both strips as drawn so far. */
export function show() {
  return JSON.stringify({ status: statusLeds.join(""), display: displayLeds.join("") });
}
