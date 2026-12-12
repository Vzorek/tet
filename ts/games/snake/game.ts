import { all, defineGame, definePackage, deviceClass, number, random, ring, run, runtime } from "../authoring.js";
import { reset, step } from "./snake.js";

// Snake on one Logic board, which is the root and the only device (README.md). The whole game is here: the game's rules
// and its local state hold the body, the next move, the food and the score. The board's screen only draws that state.
// Cells are numbered y * 10 + x, row by row from the top left.
export const game = defineGame({
  params: {
    startLength: runtime.number({ min: 1, max: 5 }, 3),
  },
  state: {
    local: {
      body: ring(100, { min: 0, max: 99 }),            // the snake's cells, tail first, head last
      heading: number({ min: 0, max: 3 }, 1),           // the way of the last step: 0 up, 1 right, 2 down, 3 left
      next: number({ min: 0, max: 3 }, 1),              // the way of the next step, as the arrows set it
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

// A middle button starts a round once none is on: a new snake and its first food; the first step comes a second later.
const start = game.input("start", { roll: random.u32(0, 2147483647) });
game.on(start, run(({ local, params, inputs, api }) => {
  reset(local, params.startLength, inputs.roll);
  api.timers.step.start(1000);
})).precondition(playing.atMost(0));

// An arrow sets the next move. One back into the snake, against the way of its last step, is refused.
game.on("up", next.set(0)).precondition(all(playing.atLeast(1), heading.isNot(2)));
game.on("right", next.set(1)).precondition(all(playing.atLeast(1), heading.isNot(3)));
game.on("down", next.set(2)).precondition(all(playing.atLeast(1), heading.isNot(0)));
game.on("left", next.set(3)).precondition(all(playing.atLeast(1), heading.isNot(1)));

// Every second the snake takes a step the next move's way (snake.ts, step): into a wall or itself, which ends the round;
// onto the food, which grows it, scores and puts a new food on a random free cell; or on. While the round goes on, the
// step starts the next.
const tick = game.timer("step");
game.on(tick, run(({ local, api }) => {
  if (step(local)) api.timers.step.start(1000);
})).precondition(playing.atLeast(1));

// A package needs a device class, though no device plays one here: the root plays the game (README.md, "What Tet lacked").
export const nobody = deviceClass({ name: "nobody" });

export default definePackage({
  root: "partial",
  classes: [nobody],
  adapters: { game: { generic: "./game-generic.ts", logic2: "./game-logic2.ts" } },
});
