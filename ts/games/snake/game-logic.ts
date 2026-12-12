import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";
import { cells, picture } from "./picture.js";

// The Logic board of either version (`logic` in game.ts; devices/logic), the root: either cross's arrows turn the snake,
// either middle button starts a round once none is on. The 10×10 shows the snake and the food, the top strip the score; all drawn from the game's state.
defineAdapter<typeof game>(game => {
  const start = () => game.events.start();

  return {
    on: {
      left_up: () => game.events.up(), left_right: () => game.events.right(),
      left_down: () => game.events.down(), left_left: () => game.events.left(),
      right_up: () => game.events.up(), right_right: () => game.events.right(),
      right_down: () => game.events.down(), right_left: () => game.events.left(),
      left_enter: start, right_enter: start,
    },
    render(paused) {
      const { display, status } = picture({
        body: cells(game.state.body), food: game.state.food.get(), playing: game.state.playing.get(),
        rounds: game.state.rounds.get(), score: game.state.score.get(),
      }, paused);
      return JSON.stringify({ status: status.join(""), display: display.join("") });
    },
  };
});
