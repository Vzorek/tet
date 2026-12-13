import { all, defineGame, definePackage, number, oneOf, random, ring, run, runtime, seconds } from "../authoring.js";
import { reset, step } from "./snake.js";

// Snake on one Logic board, which is the root and the only device (README.md). The whole game is here: the game's rules
// and its local state hold the body, the next move, the food and the score. The board's screen only draws that state.
// Cells are numbered y * 10 + x, row by row from the top left. A way is one of four; snake.ts reads it as its place, 0 up.
const ways = ["up", "right", "down", "left"] as const;
export const game = defineGame({
  params: {
    startLength: runtime.number({ min: 1, max: 5 }, 3),
  },
  state: {
    local: {
      body: ring(100, { min: 0, max: 99 }),            // the snake's cells, tail first, head last
      heading: oneOf(ways, "right"),                    // the way of the last step
      next: oneOf(ways, "right"),                       // the way of the next step, as the arrows set it
      food: number({ min: 0, max: 99 }, 0),
      draw: number({ min: 0, max: 2147483647 }, 0),     // the round's last random number (snake.ts, place)
      playing: number({ min: 0, max: 1 }, 0),
      rounds: number({ min: 0, max: 9999 }, 0),
      score: number({ min: 0, max: 100 }, 0),
      best: number({ min: 0, max: 100 }, 0),
    },
  },
});
const { heading, next, playing } = game.state.local;

// A middle button starts a round once none is on: a new snake and its first food; the game's next tick takes its first step.
const start = game.input("start", { roll: random.u32(0, 2147483647) });
game.on(start, run(({ local, params, inputs }) => {
  reset(local, params.startLength, inputs.roll);
})).precondition(playing.atMost(0));

// An arrow sets the next move. One back into the snake, against the way of its last step, is refused.
game.on("up", next.set("up")).precondition(all(playing.atLeast(1), heading.isNot("down")));
game.on("right", next.set("right")).precondition(all(playing.atLeast(1), heading.isNot("left")));
game.on("down", next.set("down")).precondition(all(playing.atLeast(1), heading.isNot("up")));
game.on("left", next.set("left")).precondition(all(playing.atLeast(1), heading.isNot("right")));

// Every second, while a round is on, the snake takes a step the next move's way (snake.ts, step): into a wall or itself,
// which ends the round; onto the food, which grows it, scores and puts a new food on a random free cell; or on.
game.every(seconds(1), run(({ local }) => {
  step(local);
})).precondition(playing.atLeast(1));

// No device class: the root plays the game alone.
export default definePackage({
  root: "partial",
  classes: [],
  adapters: { game: { generic: "./game-generic.ts", logic: "./game-logic.ts" } },
});
