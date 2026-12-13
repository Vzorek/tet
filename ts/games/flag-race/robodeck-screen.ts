/*
 * The RoboDeck's screen helper, devices/robodeck/screen.js with the types of its screen.d.ts, copied into this folder so
 * that `tet test` and `tet studio` open the folder on its own (docs/screens.md). ts/test/robodeck-screen.test.ts checks
 * that it declares the types of screen.d.ts and draws as the original does.
 */

export interface Colour {
  /** 0 to 255 each. */
  r: number;
  g: number;
  b: number;
}

const digits = "0123456789abcdef";
const letters = "abcdefghijklmnop";
const side = 64;
const black = "000000";

function byte(value: number): string {
  const clamped = Math.max(0, Math.min(255, value | 0));
  return digits.charAt(clamped >> 4) + digits.charAt(clamped & 15);
}

function hex(colour: Colour): string {
  return byte(colour.r) + byte(colour.g) + byte(colour.b);
}

/** Colours as 6 hex digits; the first is black, the background. At most 16. */
let palette = [black];
/**
 * The panel as runs of one colour, row by row from the top left, the way `show()` writes them: each run a number, 16 times
 * the place of the pixel after its last (1 to 4096) plus its palette place. Neighbouring runs have other colours. This
 * keeps a picture in a few hundred bytes of the class's memory.
 */
let runs: number[] = [];

function clear(): void {
  palette = [black];
  runs = [side * side * 16];
}

function part(text: string, at: number): number {
  return parseInt(text.substring(at, at + 2), 16);
}

/** The palette place of `colour`: its own, a new one while there are fewer than 16, else the nearest. */
function place(colour: Colour): number {
  const wanted = hex(colour);
  let index = palette.indexOf(wanted);

  if (index < 0 && palette.length < letters.length) {
    palette.push(wanted);
    index = palette.length - 1;
  }

  if (index < 0) {
    let best = Infinity;
    for (let i = 0; i < palette.length; i++) {
      let distance = 0;
      for (let at = 0; at < 6; at += 2) {
        const difference = part(palette[i], at) - part(wanted, at);
        distance += difference * difference;
      }
      if (distance < best) {
        best = distance;
        index = i;
      }
    }
  }

  return index;
}

/** Appends to `list` a run up to `to` of palette place `index`, or lengthens its last run of the same colour. */
function append(list: number[], to: number, index: number): void {
  const last = list.length - 1;
  if (last >= 0 && (list[last] & 15) === index) list[last] = to * 16 + index;
  else list.push(to * 16 + index);
}

/** Pixels `start` to `end` - 1, counted row by row from the top left, in palette place `index`. */
function paint(start: number, end: number, index: number): void {
  const next: number[] = [];
  let from = 0;

  for (let i = 0; i < runs.length; i++) {
    const to = runs[i] >> 4;
    const colour = runs[i] & 15;
    if (from < start) append(next, to < start ? to : start, colour);
    if (from <= start && start < to) append(next, end, index);
    if (to > end) append(next, to, colour);
    from = to;
  }

  runs = next;
}

/** Rows y to y + h - 1, columns x to x + w - 1, as far as they are on the panel; nothing to the palette for none. */
function area(x: number, y: number, w: number, h: number, colour: Colour): void {
  const left = Math.max(0, x | 0);
  const right = Math.min(side, (x | 0) + (w | 0));
  const top = Math.max(0, y | 0);
  const bottom = Math.min(side, (y | 0) + (h | 0));
  if (left >= right || top >= bottom) return;

  const index = place(colour);
  if (left === 0 && right === side) {
    paint(top * side, bottom * side, index);
    return;
  }

  for (let row = top; row < bottom; row++) paint(row * side + left, row * side + right, index);
}

clear();

/**
 * Column x from the left, row y from the top, 0 to 63; what is off the panel is left out, its colour too. A picture has at most 16
 * colours, black among them: a 17th is drawn as the nearest of them, until `clear()`.
 */
export const display: {
  set(x: number, y: number, colour: Colour): void;
  rect(x: number, y: number, w: number, h: number, colour: Colour): void;
  clear(): void;
} = {
  /** Column x from the left, row y from the top, 0 to 63. */
  set(x, y, colour) {
    area(x, y, 1, 1, colour);
  },
  /** The w × h pixels from column x and row y on, as far as they are on the panel. */
  rect(x, y, w, h, colour) {
    area(x, y, w, h, colour);
  },
  /** All black, and the palette empty again. */
  clear() { clear(); },
};

/** What render returns: the panel as drawn so far, its pixels as runs of one palette letter. */
export function show(): string {
  let pixels = "";
  let from = 0;

  for (let i = 0; i < runs.length; i++) {
    const to = runs[i] >> 4;
    pixels += (to - from > 1 ? String(to - from) : "") + letters.charAt(runs[i] & 15);
    from = to;
  }

  return JSON.stringify({ palette: palette.join(""), pixels: pixels });
}
