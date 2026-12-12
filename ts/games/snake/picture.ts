// What the board's screens show, drawn from the game's state alone (game.ts): no game logic here.
// Cells are numbered y * 10 + x, row by row from the top left; the body is tail first, head last.

/** The game's state as an adapter reads it. */
export interface Shown {
  body: number[];
  food: number;
  playing: number;
  rounds: number;
  score: number;
}

/** The body, as a list of cells, from the game's ring. */
export function cells(body: { size(): number; at(index: number): number | undefined }) {
  const out: number[] = [];
  for (let i = 0; i < body.size(); i++) out.push(body.at(i) as number);
  return out;
}

/** Colours as the Logic board's strips take them, `rrggbb` (docs/screens.md), ready to join. */
export type Colour = string;

export const dark: Colour = "000000";
const green: Colour = "008c00";
const head: Colour = "8cff3c";
const apple: Colour = "ff0000";
const dead: Colour = "ff2800";
/** Tally colours of the status strip, never red, which is a hard error's. */
const tally: Colour[] = ["00c800", "ffc800", "ff5a00", "c800ff", "00c8ff", "ffffff"];
const pause: Colour = "0000ff";

/** A play sign, before the first round: press a middle button. */
export const play = [12, 22, 23, 32, 33, 34, 42, 43, 44, 45, 52, 53, 54, 62, 63, 72].map(cell => cell + 1);

/**
 * The picture, a colour for each cell of the 10×10 and for each of the 5 LEDs on top. Before the first round a play
 * sign; during one the snake, its head brighter, and the food; once it is over, the snake in orange-red. The top strip
 * counts the score in fives: each LED a point, in a new colour for each five; blue while paused.
 */
export function picture(shown: Shown, paused: boolean) {
  const display: Colour[] = [];
  const status: Colour[] = [];
  for (let i = 0; i < 100; i++) display.push(dark);

  if (shown.rounds === 0) {
    for (let i = 0; i < play.length; i++) display[play[i]] = green;
  } else {
    for (let i = 0; i < shown.body.length; i++)
      display[shown.body[i]] = !shown.playing ? dead : i === shown.body.length - 1 ? head : green;
    if (shown.playing) display[shown.food] = apple;
  }

  const fives = Math.floor(shown.score / 5);
  for (let i = 0; i < 5; i++) {
    const lit = i < shown.score % 5;
    status.push(paused ? pause : lit ? tally[fives % tally.length] : fives ? tally[(fives - 1) % tally.length] : dark);
  }

  return { display, status };
}
