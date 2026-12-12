import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";
import { cells, picture } from "./picture.js";

// The Logic board of either version (`logic` in game.ts; devices/logic), the root: a press of either cross's arrows
// turns the snake, of either middle button starts a round once none is on. The 10×10 shows the snake and the food, the
// top strip the score; all drawn from the game's state.
defineAdapter<typeof game>(game => {
  const start = () => game.events.start();

  return {
    on: {
      left_up_pressed: () => game.events.up(), left_right_pressed: () => game.events.right(),
      left_down_pressed: () => game.events.down(), left_left_pressed: () => game.events.left(),
      right_up_pressed: () => game.events.up(), right_right_pressed: () => game.events.right(),
      right_down_pressed: () => game.events.down(), right_left_pressed: () => game.events.left(),
      left_enter_pressed: start, right_enter_pressed: start,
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
