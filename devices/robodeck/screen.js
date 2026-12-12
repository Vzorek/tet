/** The RoboDeck's 64×64 panel, drawn by a robodeck device adapter. See screen.d.ts and docs/screens.md. */
const digits = "0123456789abcdef";
const letters = "abcdefghijklmnop";
const side = 64;
const black = "000000";

function byte(value) {
  const clamped = Math.max(0, Math.min(255, value | 0));
  return digits.charAt(clamped >> 4) + digits.charAt(clamped & 15);
}

function hex(colour) {
  return byte(colour.r) + byte(colour.g) + byte(colour.b);
}

/** Colours as 6 hex digits; the first is black, the background. At most 16. */
let palette = [black];
/** Row by row from the top, a palette letter for each pixel. */
const rows = [];

function blank() {
  let row = "";
  for (let x = 0; x < side; x++) row += "a";
  return row;
}

function clear() {
  palette = [black];
  for (let y = 0; y < side; y++) rows[y] = blank();
}

function part(text, at) {
  return parseInt(text.substring(at, at + 2), 16);
}

/** The letter of `colour`: its place in the palette, a new place while there are fewer than 16, else the nearest. */
function letter(colour) {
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

  return letters.charAt(index);
}

/** Rows y to y + h - 1, columns x to x + w - 1, as far as they are on the panel; nothing to the palette for none. */
function area(x, y, w, h, colour) {
  const left = Math.max(0, x | 0);
  const right = Math.min(side, (x | 0) + (w | 0));
  const top = Math.max(0, y | 0);
  const bottom = Math.min(side, (y | 0) + (h | 0));
  if (left >= right || top >= bottom) return;

  const mark = letter(colour);
  let fill = "";
  for (let i = left; i < right; i++) fill += mark;
  for (let row = top; row < bottom; row++) rows[row] = rows[row].substring(0, left) + fill + rows[row].substring(right);
}

clear();

export const display = {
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
export function show() {
  const all = rows.join("");
  let pixels = "";
  let at = 0;

  while (at < all.length) {
    const mark = all.charAt(at);
    let end = at + 1;
    while (end < all.length && all.charAt(end) === mark) end++;
    pixels += (end - at > 1 ? String(end - at) : "") + mark;
    at = end;
  }

  return JSON.stringify({ palette: palette.join(""), pixels: pixels });
}
