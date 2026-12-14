import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";
import { cells, picture } from "./picture.js";

// The Logic board of either version (`logic` in game.ts; devices/logic), the root: a press of either cross's arrows
// turns the snake, of either middle button starts a round once none is on. The 10×10 shows the snake and the food, the
// top strip the score; all drawn from the game's state.
defineAdapter<typeof game, "logic">(game => {
  const start = () => game.events.start();

  return {
    on: {
      left_up_pressed: () => game.events.up(), left_right_pressed: () => game.events.right(),
      left_down_pressed: () => game.events.down(), left_left_pressed: () => game.events.left(),
      right_up_pressed: () => game.events.up(), right_right_pressed: () => game.events.right(),
      right_down_pressed: () => game.events.down(), right_left_pressed: () => game.events.left(),
      left_enter_pressed: start, right_enter_pressed: start,
    },
    render(_event, api) {
      const paused = game.paused.get();
      const { display, status } = picture({
        body: cells(game.state.local.body), food: game.state.local.food.get(), playing: game.state.local.playing.get(),
        rounds: game.state.local.rounds.get(), score: game.state.local.score.get(),
      }, paused);
      for (let i = 0; i < 100; i++) api.display.set(i % 10, Math.floor(i / 10), parseInt(display[i], 16));
      for (let i = 0; i < 5; i++) api.status.set(i, parseInt(status[i], 16));
    },
  };
});
