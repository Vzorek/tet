// The snake's moves, which the game's rules run (game.ts) on the root's local state. Every device that replays an event
// computes the same, so nothing here keeps a value between calls or reads a clock.
// Cells are numbered y * 10 + x, row by row from the top left; the body is tail first, head last.

export const size = 10;

/** Up, right, down, left. */
const dx = [0, 1, 0, -1];
const dy = [-1, 0, 1, 0];

/** The game's local state, as a rule's JS callback gets it. */
export interface Snake {
  readonly body: {
    size(): number; at(index: number): number; last(): number; has(cell: number): boolean;
    append(cell: number): void; clear(): void;
  };
  heading: number; next: number; food: number; draw: number;
  playing: number; rounds: number; score: number; best: number;
}

/**
 * The next of the round's random numbers: one Tet draw starts the round (`start`'s `roll`), and each food takes the next
 * from it, as a rule run by a timer can't hand its draw to a JS callback (README.md, "What Tet lacked").
 */
function advance(draw: number) {
  return (Math.imul(draw, 1103515245) + 12345) & 0x7fffffff;
}

/**
 * Puts the food on a random free cell: a random number below the count of free cells, then the free cells from the top
 * left, one less for each, until it is zero there. False when no cell is free.
 */
export function place(snake: Snake) {
  const free = size * size - snake.body.size();

  if (free <= 0) return false;

  snake.draw = advance(snake.draw);
  let left = (snake.draw >>> 8) % free;

  for (let cell = 0; cell < size * size; cell++) {
    if (snake.body.has(cell)) continue;

    if (left === 0) {
      snake.food = cell;
      return true;
    }

    left--;
  }

  return false;
}

/** A new round: a snake of `length` in row 4, its head at column 4, heading right, and its first food. */
export function reset(snake: Snake, length: number, roll: number) {
  snake.body.clear();
  for (let x = 5 - length; x <= 4; x++) snake.body.append(4 * size + x);

  snake.heading = 1;
  snake.next = 1;
  snake.playing = 1;
  snake.rounds += 1;
  snake.score = 0;
  snake.draw = roll;
  place(snake);
}

function over(snake: Snake) {
  snake.playing = 0;
  snake.best = Math.max(snake.best, snake.score);
}

/** Drops the tail: a ring drops only its newest element, so the rest is appended again (README.md). */
function dropTail(snake: Snake) {
  const rest: number[] = [];
  for (let i = 1; i < snake.body.size(); i++) rest.push(snake.body.at(i));

  snake.body.clear();
  for (let i = 0; i < rest.length; i++) snake.body.append(rest[i]);
}

/**
 * One step the next move's way: into a wall or itself ends the round; onto the food it grows, scores and gets a new
 * food (none free ends the round: the board is full); else it moves on. True while the round goes on.
 */
export function step(snake: Snake) {
  snake.heading = snake.next;

  const head = snake.body.last();
  const x = head % size + dx[snake.heading];
  const y = Math.floor(head / size) + dy[snake.heading];

  if (x < 0 || x >= size || y < 0 || y >= size) {
    over(snake);
    return false;
  }

  const cell = y * size + x;
  const eats = cell === snake.food;

  // The tail moves away in the same step, unless the snake grows: its cell is free to enter.
  if (snake.body.has(cell) && (eats || cell !== snake.body.at(0))) {
    over(snake);
    return false;
  }

  if (!eats) dropTail(snake);

  snake.body.append(cell);

  if (!eats) return true;

  snake.score += 1;

  if (place(snake)) return true;

  over(snake);
  return false;
}
